module Test.Indexed exposing
    ( IndexedSuite, indexed
    , toTest, testAt
    , name, size, label
    )

{-| Lets a test runner build the tests of a large suite one at a time.

An ordinary `Test` is a tree that has to exist in full before any of it runs.
A suite of ten million generated tests is then ten million test values in
memory before the first one starts. An `IndexedSuite` is made from a name, a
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

Index `i` runs as `Test.describe (label i suite) [ f i ]`, so the test of index
12 above has the label `squares #12` and, inside it, `is not negative`.

This module is one file of plain Elm with no kernel code and no import from
the rest of `eco/test`. A project that also runs its tests under another
runner (elm-test-rs, node-test-runner) can copy it into a source directory
that only that runner sees, and expose `toTest suite` there. An index gets the
same seed either way as long as its label is the outermost one, that is, when
neither the project nor the runner puts a `Test.describe` around the suite:
elm-explorations/test seeds an outermost label from the run's seed and the label
alone. (eco's native and JVM backends draw other fuzz values than JavaScript for
the same seed, because their `Bitwise` is 64-bit; the JavaScript target matches.)

Do not put the copy in a source directory eco also builds: the module would
then exist twice.

**Limit.** Under eco-test, `Test.only` and `Test.skip` inside `f i` act within
index `i` only. In the `Test` that `toTest` makes, a `Test.only` inside `f i`
also leaves out every other index that has none of its own.


# Suites

@docs IndexedSuite, indexed


# Running

@docs toTest, testAt


# Properties

@docs name, size, label

-}

import Test exposing (Test)


{-| A named suite of tests numbered from 0, each of which can be built without
building the others.

`indexed` is the only way to make one. Its size is never negative.

-}
type IndexedSuite
    = IndexedSuite
        { name : String
        , size : Int
        , build : Int -> Test
        }


{-| Creates a suite from its name, its size `n` and a function `f`. Its tests
are `f 0` to `f (n - 1)`. A negative `n` is taken as 0.
-}
indexed : String -> Int -> (Int -> Test) -> IndexedSuite
indexed suiteName n build =
    IndexedSuite
        { name = suiteName
        , size = max 0 n
        , build = build
        }


{-| Returns the suite's name, as given to `indexed`.
-}
name : IndexedSuite -> String
name (IndexedSuite suite) =
    suite.name


{-| Returns the number of tests in the suite, which is never negative.
-}
size : IndexedSuite -> Int
size (IndexedSuite suite) =
    suite.size


{-| Returns the label of index `i`: the name, a space, `#` and the index,
trimmed as `Test.describe` trims its description. Index 3 of a suite named
`"squares"` is labelled `"squares #3"`. `i` is not checked against the size.
-}
label : Int -> IndexedSuite -> String
label i (IndexedSuite suite) =
    String.trim (suite.name ++ " #" ++ String.fromInt i)


{-| Builds the test of index `i` under its label, as
`Test.describe (label i suite) [ f i ]`. Returns `Nothing` when `i` is negative
or not below the suite's size.
-}
testAt : Int -> IndexedSuite -> Maybe Test
testAt i ((IndexedSuite suite) as whole) =
    if i < 0 || i >= suite.size then
        Nothing

    else
        Just (Test.describe (label i whole) [ suite.build i ])


{-| Converts the whole suite to one ordinary `Test`, for a runner that does not
know indexed suites: the `Test.concat` of the tests `testAt` gives, in order of
their index.

The tests all exist at once in that tree, so this is for suites of a size an
ordinary runner can hold. A suite of size 0 gives `Test.concat []`, which
elm-explorations/test makes one failing test.

-}
toTest : IndexedSuite -> Test
toTest ((IndexedSuite suite) as whole) =
    Test.concat
        (List.map
            (\i -> Test.describe (label i whole) [ suite.build i ])
            (List.range 0 (suite.size - 1))
        )
