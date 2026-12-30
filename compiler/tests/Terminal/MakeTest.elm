module Terminal.MakeTest exposing (suite)

{-| Checks which kind of output `Terminal.Make.parseOutput` chooses for an
`--output` name.

A name that is only an extension, such as `.js`, does not count as having that
extension. If it were not rejected by itself, it would pass for a name with no
known extension, and the build would write a native executable called `.js`. A
`.jar` name not recognised would likewise give a native executable called
`x.jar`.

  - `.js`, `.html`, `.mlir` and `.jar` are rejected, and so is `out/.jar`, a
    folder and a bare extension.
  - `x.jar` and `build/app.jar` are runnable jars.
  - `x`, with no extension, is a native executable, and `x.mlir` is MLIR.

Among what is not tested: a `.js` or `.html` file name, the names of the null
device, and the empty string.

-}

import Expect
import Terminal.Make as Make
import Test exposing (Test, describe, test)


{-| The `parseOutput` tests.
-}
suite : Test
suite =
    describe "Terminal.Make.parseOutput"
        [ describe "rejects a bare extension"
            (List.map
                (\name ->
                    test name <|
                        \_ ->
                            Make.parseOutput name
                                |> Expect.equal Nothing
                )
                [ ".js", ".html", ".mlir", ".jar", "out/.jar" ]
            )
        , test "x.jar is a jar" <|
            \_ ->
                Make.parseOutput "x.jar"
                    |> Expect.equal (Just (Make.Jar "x.jar"))
        , test "build/app.jar is a jar" <|
            \_ ->
                Make.parseOutput "build/app.jar"
                    |> Expect.equal (Just (Make.Jar "build/app.jar"))
        , test "x is still a native executable" <|
            \_ ->
                Make.parseOutput "x"
                    |> Expect.equal (Just (Make.ELF "x"))
        , test "x.mlir is still MLIR" <|
            \_ ->
                Make.parseOutput "x.mlir"
                    |> Expect.equal (Just (Make.MLIR "x.mlir"))
        ]
