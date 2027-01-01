module C exposing (label)


label : String -> String
label name =
    if String.length name > 3 then
        name ++ ": "

    else
        String.repeat 2 name ++ ": "
