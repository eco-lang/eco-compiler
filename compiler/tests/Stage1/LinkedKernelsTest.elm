module Stage1.LinkedKernelsTest exposing (suite)

{-| Checks how the test bundle itself is built, not a compiler module. Stock
`elm make` builds it, as it builds the compiler's Stage 1, and the result must
be post-processed in the same way
(`compiler/scripts/post-process-stock-elm.js`): eco's JavaScript kernels are
linked in, and then the kernel overrides are applied, which change or add to the
kernel code.

  - Without the post-processing the bundle crashes when it loads, since the
    kernel references in eco's own modules are stubs whose body is `Debug.todo`.
  - If the overrides were applied before the kernels were linked, the `==` test
    and the `Debug.toString` test would fail: their overrides are kept only in a
    bundle that already holds the FNV kernel. With no overrides at all, the
    kernel functions `unsafeInsert` and `removeIndex` would be missing too, since
    elm/core does not define them.

The first two tests check that `HashedDict` works on the linked kernels: a
lookup after two inserts, and 300 keys of which every second one is removed.

-}

import Expect
import Hash
import HashedDict
import Test exposing (Test)


{-| The tests of the linked kernels and of the overrides.
-}
suite : Test
suite =
    Test.describe "eco kernels linked into the stock-Elm test bundle"
        [ Test.test "HashedDict get finds what insert put (FNV, SeqDict, JsArray kernels)" <|
            \_ ->
                HashedDict.empty
                    |> HashedDict.insert (Hash.hashed "a") 1
                    |> HashedDict.insert (Hash.hashed "b") 2
                    |> HashedDict.get (Hash.hashed "b")
                    |> Expect.equal (Just 2)
        , Test.test "a HashedDict grown to 300 keys and halved keeps exactly the rest (elm/core's JsArray kernel, unsafeInsert and removeIndex from the JsArrayEdit override)" <|
            \_ ->
                let
                    key i =
                        Hash.hashed ("k" ++ String.fromInt i)

                    full =
                        List.foldl (\i d -> HashedDict.insert (key i) i d) HashedDict.empty (List.range 1 300)

                    halved =
                        List.foldl (\i d -> HashedDict.remove (key i) d) full (List.filter (\i -> modBy 2 i == 0) (List.range 1 300))
                in
                List.map (\i -> HashedDict.get (key i) halved) (List.range 1 300)
                    |> Expect.equal
                        (List.map
                            (\i ->
                                if modBy 2 i == 0 then
                                    Nothing

                                else
                                    Just i
                            )
                            (List.range 1 300)
                        )
        , Test.test "== compares HashedDicts by their entries across a removal hole (the SeqDict equality override)" <|
            \_ ->
                let
                    withHole =
                        HashedDict.empty
                            |> HashedDict.insert (Hash.hashed "x") 0
                            |> HashedDict.insert (Hash.hashed "a") 1
                            |> HashedDict.remove (Hash.hashed "x")
                in
                withHole
                    |> Expect.equal (HashedDict.singleton (Hash.hashed "a") 1)
        , Test.test "Debug.toString of a \"Hashed\" value shows the value (the Hashed printing override)" <|
            \_ ->
                Debug.toString (Hash.hashed "a")
                    |> Expect.equal "\"a\""
        ]
