module Compiler.IR.InterfaceBytesTest exposing (suite)

{-| A build decides whether a compiled module has a new interface by comparing the hash of
the bytes of the interface with that of the bytes of its `.eci` file (`Builder.Build`,
BUILD\_008), where it once decoded the file and compared the values. If two different
interfaces had the same bytes, an importer would not be told of a change; if one interface
had two forms of bytes, every importer would be looked at for nothing.

The tests take the interfaces of a program and of edits of it, which are parsed from text.

What the tests establish:

  - "read back": every interface is what its bytes decode to, and that has the same bytes.
  - "edits that leave the interface": a change of a body, a comment, another order of the
    definitions and a definition that is not exposed leave the bytes as they are.
  - "edits that change the interface": each of several changes of what a module declares or
    exposes changes the bytes.
  - "both rules": for every two of these interfaces, as the old one and the new one, comparing
    the decoded old one with the new one says the same as comparing the hashes of their bytes.

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.AST.SourceBuilder exposing (makeModule, unitExpr)
import Compiler.Elm.Package as Pkg
import Compiler.IR.Canonical.Interface as I
import Compiler.IR.Source as Src
import Compiler.Parse.Module as M
import Eco.Hash
import Expect
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "The bytes of an interface stand for it (BUILD_008)"
        [ test "read back" <|
            \_ ->
                List.map
                    (\( name, text ) ->
                        ( name
                        , Result.map
                            (\iface ->
                                case BD.decode I.interfaceDecoder (bytesOf iface) of
                                    Just back ->
                                        ( back == iface, hashOf back == hashOf iface )

                                    Nothing ->
                                        ( False, False )
                            )
                            (interfaceOf text)
                        )
                    )
                    all
                    |> Expect.equal (List.map (\( name, _ ) -> ( name, Ok ( True, True ) )) all)
        , test "edits that leave the interface" <|
            \_ ->
                List.map (\( name, text ) -> ( name, Result.map2 (\a b -> ( a == b, hashOf a == hashOf b )) (interfaceOf source) (interfaceOf text) )) same
                    |> Expect.equal (List.map (\( name, _ ) -> ( name, Ok ( True, True ) )) same)
        , test "edits that change the interface" <|
            \_ ->
                List.map (\( name, text ) -> ( name, Result.map2 (\a b -> ( a == b, hashOf a == hashOf b )) (interfaceOf source) (interfaceOf text) )) changed
                    |> Expect.equal (List.map (\( name, _ ) -> ( name, Ok ( False, False ) )) changed)
        , test "both rules" <|
            \_ ->
                let
                    made : List ( String, I.Interface )
                    made =
                        List.filterMap (\( name, text ) -> Result.toMaybe (interfaceOf text) |> Maybe.map (Tuple.pair name)) all

                    -- The rule that decoded the old file, and the rule that compares hashes.
                    disagree : ( String, I.Interface ) -> ( String, I.Interface ) -> Maybe ( String, String )
                    disagree ( oldName, old ) ( newName, new ) =
                        if (BD.decode I.interfaceDecoder (bytesOf old) == Just new) == (hashOf old == hashOf new) then
                            Nothing

                        else
                            Just ( oldName, newName )
                in
                ( List.length made, List.concatMap (\old -> List.filterMap (disagree old) made) made )
                    |> Expect.equal ( List.length all, [] )
        ]


{-| The bytes that the `.eci` file of an interface has.
-}
bytesOf : I.Interface -> Bytes
bytesOf iface =
    BE.encode (I.interfaceEncoder iface)


{-| The hash that a build takes of an interface.
-}
hashOf : I.Interface -> String
hashOf iface =
    Eco.Hash.bytes128 (bytesOf iface)


{-| The interface of a program, as a build makes it for a module of an application.
-}
interfaceOf : String -> Result String I.Interface
interfaceOf text =
    case M.fromByteString M.Application text of
        Ok (Src.Module m) ->
            let
                (Src.Module template) =
                    makeModule "unused" unitExpr
            in
            Pipeline.runToTypeCheck (Src.Module { m | imports = template.imports })
                |> Result.map (\{ canonical, annotations } -> I.fromModule Pkg.dummyName canonical annotations)

        Err _ ->
            Err "the text does not parse"


{-| The program and every edit of it, each with a name for the failure messages.
-}
all : List ( String, String )
all =
    ( "the program", source ) :: same ++ changed


{-| `source` with `old` replaced by `new`, which must be in it.
-}
edited : String -> String -> String
edited old new =
    if String.contains old source then
        String.replace old new source

    else
        "the text to replace is not in the program"


{-| Edits that leave the interface as it is.
-}
same : List ( String, String )
same =
    [ ( "a body", edited "Full (n + 1)" "Full (n + 2)" )
    , ( "a comment", edited "fill : Cup -> Cup" "-- fills it\nfill : Cup -> Cup" )
    , ( "a body that is not exposed", edited "hidden n =\n    n + 1" "hidden n =\n    n + 2" )
    , ( "the type of what is not exposed", edited "hidden n =\n    n + 1" "hidden n =\n    n ++ \"\"" )
    , ( "one more that is not exposed", edited "hidden n =" "other =\n    0\n\n\nhidden n =" )
    , ( "another order", edited (fillText ++ "\n\n\n" ++ swapText) (swapText ++ "\n\n\n" ++ fillText) )
    ]


{-| Edits that change the interface.
-}
changed : List ( String, String )
changed =
    [ ( "an annotation", edited "zero : Int" "zero : Float" )
    , ( "the name of a type variable", edited "swap : ( a, b ) -> ( b, a )" "swap : ( x, b ) -> ( b, x )" )
    , ( "a type that is inferred", edited "origin =\n    { x = 0, y = 0 }" "origin =\n    { x = 0, y = 0.5 }" )
    , ( "one more exposed", edited "exposing (Cup(..), Point, Shut, fill, origin, size, swap, zero)" "exposing (Cup(..), Point, Shut, fill, hidden, origin, size, swap, zero)" )
    , ( "one less exposed", edited "exposing (Cup(..), Point, Shut, fill, origin, size, swap, zero)" "exposing (Cup(..), Point, Shut, fill, origin, size, zero)" )
    , ( "a type without its constructors", edited "exposing (Cup(..)," "exposing (Cup," )
    , ( "a type that is not exposed any more", edited "Point, Shut, fill" "Point, fill" )
    , ( "an argument of a constructor", edited "= Shut Int" "= Shut Float" )
    , ( "one more constructor", edited "| Full Int" "| Full Int\n    | Broken" )
    , ( "the order of the constructors", edited "= Empty\n    | Full Int" "= Full Int\n    | Empty" )
    , ( "a constructor of a type that is not exposed", edited "= Secret Int" "= Secret Float" )
    , ( "one more type that is not exposed", edited "type Private" "type Unused\n    = Unused\n\n\ntype Private" )
    , ( "a field of an alias", edited "{ x : Int, y : Int }" "{ x : Int, y : Float }" )
    , ( "a parameter of an alias", edited "type alias Pair a =\n    ( a, a )" "type alias Pair b =\n    ( b, b )" )
    , ( "an alias that is not exposed", edited "type alias Pair a =\n    ( a, a )" "type alias Pair a =\n    ( a, Int )" )
    ]


{-| The definition of `fill` in the program, which one edit moves.
-}
fillText : String
fillText =
    """fill : Cup -> Cup
fill cup =
    case cup of
        Empty ->
            Full 1

        Full n ->
            Full (n + 1)"""


{-| The definition of `swap` in the program, which one edit moves.
-}
swapText : String
swapText =
    """swap : ( a, b ) -> ( b, a )
swap ( a, b ) =
    ( b, a )"""


{-| The program before the edits.
-}
source : String
source =
    """
module Test exposing (Cup(..), Point, Shut, fill, origin, size, swap, zero)


type Cup
    = Empty
    | Full Int


type Shut
    = Shut Int


type Private
    = Secret Int


type alias Point =
    { x : Int, y : Int }


type alias Pair a =
    ( a, a )


""" ++ fillText ++ """


""" ++ swapText ++ """


size : Cup -> Int
size cup =
    case cup of
        Empty ->
            0

        Full n ->
            n


origin =
    { x = 0, y = 0 }


zero : Int
zero =
    0


hidden n =
    n + 1
"""
