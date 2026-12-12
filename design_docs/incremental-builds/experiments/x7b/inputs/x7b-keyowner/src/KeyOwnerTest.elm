module KeyOwnerTest exposing (main)

{-| X7b input, top module: imports K.Base and K.Mid. -}

-- CHECK: twice: (104,124)
-- CHECK: ops: [50,12,10,-3,13]

import Html exposing (text)
import K.Base as Base exposing (Op(..))
import K.Mid as Mid


main =
    let
        _ =
            Debug.log "twice" ( Base.twiceI (\y -> y + 2) 100, Mid.midTwice 4 - 80 )

        ops =
            Mid.midOps ++ [ Op (\y -> y - 8), Op (Base.pick False |> (>>) (\z -> z * 3)) ]

        _ =
            Debug.log "ops" (Base.runOps ops 5)
    in
    text "done"
