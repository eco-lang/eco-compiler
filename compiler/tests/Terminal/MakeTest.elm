module Terminal.MakeTest exposing (suite)

{-| Regression test for Terminal.Make.parseOutput: `hasExt` requires a
non-empty base name, so an `--output` of just `.js`, `.html` or `.mlir` once
failed every extension check and fell through to a native ELF target. Such a
name is now rejected.

Also: a `.jar` name is a runnable jar (plans/jvm-phase2-08-driver.md), no
longer a native executable named `x.jar`; a bare `.jar` is rejected like the
other extensions; a name with no known extension is still native.
-}

import Expect
import Terminal.Make as Make
import Test exposing (Test, describe, test)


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
