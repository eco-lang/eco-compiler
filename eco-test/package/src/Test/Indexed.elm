module Test.Indexed exposing
    ( IndexedSuite, indexed
    , toTest, testAt
    , name, size, label
    )

{-| A test suite whose tests are made from their index, on demand.

An ordinary `Test` is a tree that has to exist in full before any of it runs.
A suite of ten million generated tests is then ten million test values in
memory before the first one starts. An `IndexedSuite` holds only a name, a
size and a function from an index to a test, so a runner that understands it
(eco-test) builds test `i` when it is about to run it and drops it afterwards.

    import Expect
    import Test exposing (Test)
    import Test.Indexed exposing (IndexedSuite)

    squares : IndexedSuite
    squares =
        Test.Indexed.indexed "squares" 1000000 <|
            \i ->
                Test.test "is not negative" <|
                    \_ -> Expect.atLeast 0 (i * i)

Index `i` runs as `Test.describe (label i suite) [ f i ]`, so the test above
is reported as `squares #12 → is not negative`.

This module is one file of plain Elm with no kernel code and no import from
the rest of `eco/test`. A project that also runs its tests under another
runner (elm-test-rs, node-test-runner) can copy it into a source directory
that only that runner sees, and expose `toTest suite` there. Seeds are the
same either way: elm-explorations/test seeds every top-level labelled test
from the run's seed and its label, whatever comes before it, and every index
here has its own top-level label. (eco's native and JVM backends draw other
fuzz values than JavaScript for the same seed, because their `Bitwise` is
64-bit; the JavaScript target matches.)

Do not put the copy in a source directory eco also builds: the module would
then exist twice.

**Limit.** `Test.only` and `Test.skip` inside `f i` act within index `i` only.
Under another runner, a `Test.only` anywhere restricts the whole run.


# Suites

@docs IndexedSuite, indexed


# Running

@docs toTest, testAt


# Properties

@docs name, size, label

-}

import Test exposing (Test)


{-| A named suite of `size` tests, test `i` made by a function of `i`.
-}
type IndexedSuite
    = IndexedSuite
        { name : String
        , size : Int
        , build : Int -> Test
        }


{-| `indexed name n f` is the suite of the tests `f 0` … `f (n - 1)`. A
negative `n` is taken as 0.
-}
indexed : String -> Int -> (Int -> Test) -> IndexedSuite
indexed suiteName n build =
    IndexedSuite
        { name = suiteName
        , size = max 0 n
        , build = build
        }


{-| The suite's name, as given to `indexed`.
-}
name : IndexedSuite -> String
name (IndexedSuite suite) =
    suite.name


{-| The number of tests in the suite, never negative.
-}
size : IndexedSuite -> Int
size (IndexedSuite suite) =
    suite.size


{-| The label of index `i`: the name, a space, `#` and the index, trimmed as
`Test.describe` trims its description. Index 3 of a suite named `"squares"`
is labelled `"squares #3"`.
-}
label : Int -> IndexedSuite -> String
label i (IndexedSuite suite) =
    String.trim (suite.name ++ " #" ++ String.fromInt i)


{-| The test of index `i`, as eco-test runs it:
`Test.describe (label i suite) [ f i ]`. `Nothing` when `i` is not in
`[0, size)`.
-}
testAt : Int -> IndexedSuite -> Maybe Test
testAt i ((IndexedSuite suite) as whole) =
    if i < 0 || i >= suite.size then
        Nothing

    else
        Just (Test.describe (label i whole) [ suite.build i ])


{-| The whole suite as one ordinary `Test`, for a runner that does not know
indexed suites: the `Test.concat` of `testAt i` for every index, in order.

The tests all exist at once in that tree, so this is for suites of a size an
ordinary runner can hold. A suite of size 0 gives `Test.concat []`, which
elm-explorations/test reports as one failing test ("This `concat` has no
tests in it").

-}
toTest : IndexedSuite -> Test
toTest ((IndexedSuite suite) as whole) =
    Test.concat
        (List.map
            (\i -> Test.describe (label i whole) [ suite.build i ])
            (List.range 0 (suite.size - 1))
        )
