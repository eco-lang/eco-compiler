module SourceIR.AliasedResultCases exposing (expectSuite)

{-| Functions that take apart an argument and have an alias of a function type as
the result in their annotation, though they are written with the arguments of the
alias too:

    type alias Reader a =
        Int -> a

    pickChar : ( Char, Char ) -> Reader Char
    pickChar ( a, b ) k =
        ...

The body has the type `Char`. It must not get the type `Reader Char`, which is what
stands after the first arrow of the annotation (TOPT\_004). Each function is passed as
a value to a function whose parameter has the alias in its type. Without such a use
the type checker gives the annotation back with the alias expanded, and nothing
is tested.

The cases assert nothing themselves: each program is given to the expectation of the
caller. Each is the source text of a module named `Test` that defines `testValue`. The
cases, by label:

  - "Raw results": the results are `Int`, `Float` and `Char`.
  - "Results with a form of their own": the results are a `Maybe` and a custom type,
    whose values can be held in another form than that of a function (MONO\_052).
  - "Partial application": the function has one more argument, before the pair, and is
    applied to it where it is passed.
  - "Tail recursion": the function calls itself in tail position.
  - "State functions in a recursive group": the function and its user call each other,
    and the result is a pair. The compiler has such functions
    (`Compiler.Monomorphize.Solver.Translate.translateIfBranch`).

-}

import Compiler.BulkCheck exposing (TestCase, bulkCheck)
import Compiler.Core.Annotation as A
import Compiler.Elm.Interface.Basic as Basic
import Compiler.IR.Source as Src
import Compiler.Parse.Module as Parse
import Dict
import Expect exposing (Expectation)
import Test exposing (Test)


{-| Builds one test, named "Aliased function results " followed by `condStr`, that
passes when `expectFn` passes on every program, and otherwise fails with the label of
the first one it fails on.
-}
expectSuite : (Src.Module -> Expectation) -> String -> Test
expectSuite expectFn condStr =
    Test.test ("Aliased function results " ++ condStr) <|
        \_ -> bulkCheck (testCases expectFn)


testCases : (Src.Module -> Expectation) -> List TestCase
testCases expectFn =
    List.map
        (\( label, body ) ->
            { label = label
            , run =
                \_ ->
                    case parse body of
                        Ok modul ->
                            expectFn modul

                        Err message ->
                            Expect.fail message
            }
        )
        programs


{-| Parses `body` after a module header, and keeps only the imports that the mock
interfaces can resolve.
-}
parse : String -> Result String Src.Module
parse body =
    case Parse.fromByteString Parse.Application ("module Test exposing (..)\n\n" ++ body) of
        Ok (Src.Module m) ->
            Ok (Src.Module { m | imports = List.filter isMockImport m.imports })

        Err _ ->
            Err "fixture failed to parse"


{-| Whether an import names one of the mock interfaces.
-}
isMockImport : Src.Import -> Bool
isMockImport (Src.Import ( _, A.At _ name ) _ _) =
    Dict.member name Basic.testIfaces


{-| The label of each case and its source after the module header.
-}
programs : List ( String, String )
programs =
    [ ( "Raw results"
      , """type alias Reader a =
    Int -> a


run : (( a, a ) -> Reader a) -> List ( a, a ) -> a -> Int -> a
run f items z n =
    case items of
        [] ->
            z

        x :: rest ->
            run f rest (f x n) (n + 1)


pickInt : ( Int, Int ) -> Reader Int
pickInt ( a, b ) k =
    if k > 3 then
        a

    else
        b


pickFloat : ( Float, Float ) -> Reader Float
pickFloat ( a, b ) k =
    if k > 3 then
        a

    else
        b


pickChar : ( Char, Char ) -> Reader Char
pickChar ( a, b ) k =
    if k > 3 then
        a

    else
        b


testValue : ( Int, Float, Char )
testValue =
    ( run pickInt [ ( 1, 2 ), ( 3, 4 ) ] 0 3
    , run pickFloat [ ( 1.5, 2.5 ), ( 3.5, 4.5 ) ] 0 3
    , run pickChar [ ( 'a', 'b' ), ( 'c', 'd' ) ] 'z' 3
    )
"""
      )
    , ( "Results with a form of their own"
      , """type Shape
    = Dot
    | Line String
    | Box Int Int


type alias Reader a =
    Int -> a


run : (( a, a ) -> Reader a) -> List ( a, a ) -> a -> Int -> a
run f items z n =
    case items of
        [] ->
            z

        x :: rest ->
            run f rest (f x n) (n + 1)


pickMaybe : ( Maybe String, Maybe String ) -> Reader (Maybe String)
pickMaybe ( a, b ) k =
    if k > 3 then
        a

    else
        b


pickShape : ( Shape, Shape ) -> Reader Shape
pickShape ( a, b ) k =
    if k > 3 then
        a

    else
        b


testValue : ( Maybe String, Shape )
testValue =
    ( run pickMaybe [ ( Just "a", Nothing ), ( Nothing, Just "d" ) ] Nothing 3
    , run pickShape [ ( Dot, Line "l" ), ( Box 1 2, Dot ) ] Dot 3
    )
"""
      )
    , ( "Partial application"
      , """type alias Reader a =
    Int -> a


run : (( a, a ) -> Reader a) -> List ( a, a ) -> a -> Int -> a
run f items z n =
    case items of
        [] ->
            z

        x :: rest ->
            run f rest (f x n) (n + 1)


pickAt : Int -> ( Char, Char ) -> Reader Char
pickAt i ( a, b ) k =
    if k > i then
        a

    else
        b


testValue : Char
testValue =
    run (pickAt 3) [ ( 'a', 'b' ), ( 'c', 'd' ) ] 'z' 3
"""
      )
    , ( "Tail recursion"
      , """type alias Reader a =
    Int -> a


run : (( a, a ) -> Reader a) -> List ( a, a ) -> a -> Int -> a
run f items z n =
    case items of
        [] ->
            z

        x :: rest ->
            run f rest (f x n) (n + 1)


count : ( Int, Int ) -> Reader Int
count ( a, b ) k =
    if k <= 0 then
        a

    else
        count ( b, a + 1 ) (k - 1)


testValue : Int
testValue =
    run count [ ( 1, 2 ), ( 3, 4 ) ] 0 3
"""
      )
    , ( "State functions in a recursive group"
      , """type alias State =
    { count : Int, last : Int }


type alias Step a =
    State -> ( a, State )


traverse : (a -> Step b) -> List a -> State -> ( List b, State )
traverse f items s =
    case items of
        [] ->
            ( [], s )

        x :: rest ->
            case f x s of
                ( b, s1 ) ->
                    case traverse f rest s1 of
                        ( bs, s2 ) ->
                            ( b :: bs, s2 )


both : ( Int, Int ) -> Step ( Int, Int )
both ( a, b ) s0 =
    case sum a s0 of
        ( x, s1 ) ->
            case sum b s1 of
                ( y, s2 ) ->
                    ( ( x, y ), s2 )


sum : Int -> Step Int
sum n s =
    if n <= 0 then
        ( s.count, { s | last = n } )

    else
        case traverse both [ ( n - 1, n - 2 ) ] { s | count = s.count + n } of
            ( _, s1 ) ->
                ( s1.count, s1 )


testValue : Int
testValue =
    case sum 3 { count = 0, last = 0 } of
        ( n, _ ) ->
            n
"""
      )
    ]
