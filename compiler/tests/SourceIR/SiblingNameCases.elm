module SourceIR.SiblingNameCases exposing (expectSuite)

{-| Programs in which two variables of one function have the same name, each in a part of the function that the other is not in scope in.
Elm allows that, since neither hides the other. A pass that keeps what it knows of a local by the local's name must forget it where the local
goes out of scope; otherwise it takes one variable for the other.

This module asserts nothing itself. `expectSuite` hands each program to the
caller's expectation, which decides what the program is run through and what
counts as passing.

Each program is the source text of a module named `Test`, parsed as an application module, without the default imports of modules that the
mock interfaces of the tests do not have. The cases, by label:

  - "pattern variable and lambda parameter": the pattern variable is a `Float`, the parameter an open number.
  - "pattern variable of the function's type variable, and lambda parameter": as before, where the function is used at `Float`.
  - "local function and let of a tuple": a polymorphic local function, and a tuple with a number and a list whose element type is the
    enclosing function's type variable.
  - "local loop and let of a tuple": as before, with a tail-recursive local function.
  - "destructured function and lambda parameter": the names of a destructured pair are functions, the parameters are not.

-}

import Compiler.BulkCheck exposing (TestCase, bulkCheck)
import Compiler.Core.Annotation as A
import Compiler.Elm.Interface.Basic as Basic
import Compiler.IR.Source as Src
import Compiler.Parse.Module as Parse
import Dict
import Expect exposing (Expectation)
import Test exposing (Test)


{-| Builds one test, named "Sibling name programs " followed by `condStr`, that
passes `expectFn` each program in order through
`Compiler.BulkCheck.bulkCheck`, so the first failing program ends the test and
is the one reported.
-}
expectSuite : (Src.Module -> Expectation) -> String -> Test
expectSuite expectFn condStr =
    Test.test ("Sibling name programs " ++ condStr) <|
        \_ -> bulkCheck (testCases expectFn)


{-| Returns one case per program, each running `expectFn` on it.
-}
testCases : (Src.Module -> Expectation) -> List TestCase
testCases expectFn =
    List.map (\( label, text ) -> { label = label, run = \_ -> runSource expectFn text }) programs


{-| Runs `expectFn` on the module parsed from `text` as an application module,
with the imports of modules the mock interfaces lack dropped, or fails when
`text` does not parse.
-}
runSource : (Src.Module -> Expectation) -> String -> Expectation
runSource expectFn text =
    case Parse.fromByteString Parse.Application text of
        Ok (Src.Module m) ->
            expectFn (Src.Module { m | imports = List.filter isMockImport m.imports })

        Err _ ->
            Expect.fail ("fixture does not parse:\n" ++ text)


{-| Whether an import names one of the mock interfaces.
-}
isMockImport : Src.Import -> Bool
isMockImport (Src.Import ( _, A.At _ name ) _ _) =
    Dict.member name Basic.testIfaces


{-| The programs, by label, as source text.
-}
programs : List ( String, String )
programs =
    [ ( "pattern variable and lambda parameter"
      , """module Test exposing (..)

type Shape
    = Dot
    | Box Int Float

sizes : Shape -> Int
sizes s =
    (case s of
        Dot ->
            1

        Box v1 v2 ->
            v1
    )
        + List.length (List.map (\\v2 -> v2 + 1) [ 1 ])

testValue : Int
testValue =
    sizes (Box 1 2.5) + sizes Dot
"""
      )
    , ( "pattern variable of the function's type variable, and lambda parameter"
      , """module Test exposing (..)

sizes : List a -> Int
sizes items =
    (case items of
        v :: _ ->
            List.length [ v ]

        [] ->
            0
    )
        + List.length (List.map (\\v -> v + 1) [ 1 ])

testValue : Int
testValue =
    sizes [ 1.5 ]
"""
      )
    , ( "local function and let of a tuple"
      , """module Test exposing (..)

sizes : List a -> Int
sizes items =
    (let
        v x =
            x
     in
     v 1 + List.length (v [ 'a' ])
    )
        + (let
            v =
                ( 1, items )
           in
           List.length (Tuple.second v) + Tuple.first v
          )

testValue : Int
testValue =
    sizes [ 1.5 ]
"""
      )
    , ( "local loop and let of a tuple"
      , """module Test exposing (..)

sizes : List a -> Int
sizes items =
    (let
        v n =
            if n <= 0 then
                0

            else
                v (n - 1)
     in
     v 3
    )
        + (let
            v =
                ( 5, items )
           in
           List.length (Tuple.second v) + Tuple.first v
          )

testValue : Int
testValue =
    sizes [ 1.5 ]
"""
      )
    , ( "destructured function and lambda parameter"
      , """module Test exposing (..)

sizes : List a -> Int
sizes items =
    (let
        ( f, n ) =
            ( \\x -> x, 3 )
     in
     f n
    )
        + List.length (List.map (\\f -> [ f ]) items)
        + List.length (List.map (\\n -> n + 1) [ 1 ])

testValue : Int
testValue =
    sizes [ 1.5 ]
"""
      )
    ]
