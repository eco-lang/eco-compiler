module SourceIR.StubFactCases exposing (programs)

{-| Programs whose modules have, between them, a fact of almost every kind that a stub holds (`Compiler.IR.Typed.Stub`): the node of an incoming and of an
outgoing port, and of constructors of each sort; a definition that is one reference to a function, a kernel function or a constructor; functions and
values that refer to each other; many parameters; a large body.

Two kinds are not here, since the test pipeline has no interface of the modules that they need: a use of `Debug`, and an effect manager.

They are texts. The one that names kernel functions is parsed as a module of elm/core, which gets no default imports.

@docs programs

-}

import Compiler.Core.Annotation as A
import Compiler.Elm.Interface.Basic as Basic
import Compiler.Elm.Package as Pkg
import Compiler.IR.Source as Src
import Compiler.Parse.Module as Parse
import Dict


{-| Each program with its label, or the reason why it does not parse.
-}
programs : List ( String, Result String Src.Module )
programs =
    [ ( "ports", parse Parse.Application ports )
    , ( "definitions of every sort", parse Parse.Application definitions )
    , ( "kernel functions", parse (Parse.Package Pkg.core) kernels )
    ]


parse : Parse.ProjectType -> String -> Result String Src.Module
parse kind source =
    case Parse.fromByteString kind source of
        Ok (Src.Module m) ->
            Ok (Src.Module { m | imports = List.filter isMockImport m.imports })

        Err _ ->
            Err "the program does not parse"


{-| Whether an import names one of the interfaces that the test pipeline has.
-}
isMockImport : Src.Import -> Bool
isMockImport (Src.Import ( _, A.At _ name ) _ _) =
    Dict.member name Basic.testIfaces


ports : String
ports =
    """port module Test exposing (..)

import Json.Decode
import Json.Encode


port inp : (Int -> msg) -> Sub msg


port out : Int -> Cmd msg


testValue =
    1
"""


definitions : String
definitions =
    """module Test exposing (..)


type Colour
    = Red
    | Green
    | Blue


type Wrapped
    = Wrapped Int


type Shape
    = Dot
    | Line Int Int
    | Box Int Int Int


type alias Ints =
    List Int


type alias Point =
    { x : Int, y : Int }


origin : Point
origin =
    Point 0 0


type Loop
    = Loop Int (() -> Loop)


favourite : Colour
favourite =
    Blue


wrap : Int -> Wrapped
wrap =
    Wrapped


line : Int -> Int -> Shape
line =
    Line


five : Int -> Int -> Int -> Int -> Int -> Int
five a b c d e =
    a + b * c - d + e


size : List a -> Int
size =
    List.length


again : Int -> Int -> Int -> Int -> Int -> Int
again =
    five


numbers : Ints
numbers =
    [ five 1 2 3 4 5, five 2 3 4 5 6, five 3 4 5 6 7, five 4 5 6 7 8, five 5 6 7 8 9, five 6 7 8 9 10, five 7 8 9 10 11 ]


addAll : number -> number -> number
addAll a b =
    a + b


larger : comparable -> comparable -> comparable
larger a b =
    if a < b then
        b

    else
        a


ones : Loop
ones =
    Loop 1 (\\_ -> twos)


twos : Loop
twos =
    Loop (five 1 1 1 1 1) (\\_ -> ones)


isEven : Int -> Int -> Bool
isEven n extra =
    if n == 0 then
        extra == extra

    else
        isOdd (n - 1) extra


isOdd : Int -> Int -> Bool
isOdd n extra =
    if n == 0 then
        extra /= extra

    else
        isEven (n - 1) (extra + extra * extra - extra + extra * extra)


testValue =
    addAll 1 (again 1 2 3 4 5)
"""


kernels : String
kernels =
    """module Test exposing (..)

import Basics exposing (..)


added : Int -> Int -> Int
added =
    Elm.Kernel.Basics.add


half : Float -> Float
half x =
    Elm.Kernel.Basics.fdiv x (Elm.Kernel.Basics.sqrt 4.0)


testValue : Int
testValue =
    added 1 2
"""
