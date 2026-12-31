module T exposing (Opt(..), text)


type Opt
    = None
    | Some String


text : Opt -> String
text o =
    case o of
        None ->
            "-"

        Some s ->
            s
