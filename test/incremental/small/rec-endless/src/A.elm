module A exposing (main)

import Platform
import Use


main : Program () Int Int
main =
    Platform.worker { init = \_ -> ( Use.all 1, Cmd.none ), update = \msg model -> ( msg + model, Cmd.none ), subscriptions = \_ -> Sub.none }
