module Show exposing (go)

import T


go : T.Item -> String
go item =
    Debug.toString [ Just item ]
