module Main exposing (main)

{-| The entry module of the program that `test/scripts/check-unit-cache.py` compiles and edits. It uses each
reader at the values that `Make` gives. It is only compiled.
-}

import Callback
import Capture
import Carry
import Construct
import Decode
import Encode
import Make
import Match
import Null
import Param
import Pick
import Project
import Show


{-| The sum of the uses of the readers, which makes `main` need them.
-}
total : Int
total =
    Tuple.second (Carry.rotate 3 Make.carried)
        + Match.countSized Make.newCtor 0
        + List.length (Param.copies 3 Make.secondCtor [])
        + Project.sumSecond Make.fieldKind 0
        + List.length (Construct.sized 3 Make.build)
        + Null.countNothing Make.payloads 0
        + List.length (Callback.run [ 1, 2, 3 ])
        + List.length [ Pick.pick 2 Make.resultOnly ]
        + List.length (List.concatMap (\f -> f 5) (Capture.delayed 2 Make.captured []))
        + decodedSize
        + String.length (Show.compareShown 2 Make.shown Make.shown)


decodedSize : Int
decodedSize =
    Decode.decodeAll [ Encode.bytesOf Make.encoded ] []
        |> List.filterMap identity
        |> (\more -> Make.sizeOfDecoded (more ++ Make.decoded) 0)


main : Program () Int ()
main =
    Platform.worker
        { init = \_ -> ( total, Cmd.none )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
