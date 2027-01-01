module Compiler.Facts.PartsTest exposing (suite)

{-| Tests of the names in the files that hold the facts for the next build (`Compiler.Facts.Parts`). The two formats have tests of their own:
`Compiler.Facts.UnitFileTest` and `Compiler.Facts.IndexFileTest`.

  - "names": two symbols have two names, and a name is the same in each run.

-}

import Compiler.Facts.Parts as Parts
import Expect
import Test exposing (Test, describe, test)


{-| The test listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.Facts.Parts"
        [ test "names" <|
            \_ ->
                Expect.all
                    [ \_ -> Expect.notEqual (Parts.nameOf "Main_f_$_1") (Parts.nameOf "Main_f_$_2")
                    , \_ -> Expect.equal (Parts.nameOf "Main_f_$_1") (Parts.nameOf (String.join "_" [ "Main", "f", "$", "1" ]))
                    ]
                    ()
        ]
