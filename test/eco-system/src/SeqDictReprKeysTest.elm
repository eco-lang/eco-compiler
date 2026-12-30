module SeqDictReprKeysTest exposing (main)

{-| The compiler can choose a different heap representation for a type according to its shape, and
SeqDict's code is generic in its keys and values. If that code misread one representation, only
dictionaries of such keys or values would go wrong.

The key types here are a one-constructor wrapper, a user type shaped like `Maybe`, a tagged union, a
record, a tuple, a `Maybe` of a tuple, Strings (literal, concatenated, sliced, from a list, and long
ones meant to be ropes) and Floats, infinities included. `wrapperValues` has the wrapper as the type
of the values. `exercise` says what is checked for each.

`crossForms` looks keys up with equal keys built another way: a String as a concatenation, a slice
or from a list, and 0 as -0.

-}

-- ENV: ECO_SEQDICT_VALIDATE=1
-- CHECK: wrapper: [True,True,True,True,True,True]
-- CHECK: maybeShaped: [True,True,True,True,True,True]
-- CHECK: tagged: [True,True,True,True,True,True]
-- CHECK: record: [True,True,True,True,True,True]
-- CHECK: tuple: [True,True,True,True,True,True]
-- CHECK: maybeTuple: [True,True,True,True,True,True]
-- CHECK: strings: [True,True,True,True,True,True]
-- CHECK: floats: [True,True,True,True,True,True]
-- CHECK: wrapperValues: [True,True,True,True,True,True]
-- CHECK: crossForms: [True,True,True,True,True]

import SeqDict exposing (SeqDict)
import System
import Task


{-| A wrapper of one Int, which the compiler may erase to the Int itself.
-}
type Id
    = Id Int


{-| A user type with the shape of `Maybe`: one empty constructor and one with a field.
-}
type Opt
    = None
    | Some ( Int, Int )


{-| A union with an empty constructor, a Float field and a record field.
-}
type Shape
    = Dot
    | Circle Float
    | Box { w : Int, h : Int }


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Returns the results of the checks on a SeqDict of `keys`, which must be distinct, each mapped to
`value i` for its position `i`. The first key and every second one after it are removed, and `bump`
is then applied to the values that are left. In order:

  - every key of the full SeqDict is found with its value;
  - the entries left after the removals are the right ones, in order;
  - so are those after `bump`, which does not bring a removed key back;
  - the SeqDict with the removals equals one built without the removed keys;
  - `unorderedEquals` holds with one built in the reverse order;
  - `foldr` visits the entries in the order `toList` gives them, from last to first.

-}
exercise : (Int -> v) -> (v -> v) -> List k -> List Bool
exercise value bump keys =
    let
        pairs =
            List.indexedMap (\i k -> ( k, value i )) keys

        d =
            SeqDict.fromList pairs

        ( evens, odds ) =
            List.partition (\( i, _ ) -> modBy 2 i == 0) (List.indexedMap Tuple.pair pairs)
                |> Tuple.mapBoth (List.map Tuple.second) (List.map Tuple.second)

        removed =
            List.foldl (\( k, _ ) acc -> SeqDict.remove k acc) d evens

        updated =
            List.foldl (\k acc -> SeqDict.update k (Maybe.map bump) acc) removed keys
    in
    [ List.all (\( k, v ) -> SeqDict.get k d == Just v) pairs
    , SeqDict.toList removed == odds
    , SeqDict.toList updated == List.map (Tuple.mapSecond bump) odds
    , removed == SeqDict.fromList odds
    , SeqDict.unorderedEquals removed (SeqDict.fromList (List.reverse odds))
    , SeqDict.foldr (\k v acc -> ( k, v ) :: acc) [] updated == SeqDict.toList updated
    ]


{-| Returns the 41 keys that `f` gives for 0 to 40.
-}
intKeys : (Int -> k) -> List k
intKeys f =
    List.map f (List.range 0 40)


{-| Logs one line for each group of checks.
-}
report : () -> ()
report () =
    let
        _ =
            Debug.log "wrapper" (exercise identity ((+) 1) (intKeys Id))

        _ =
            Debug.log "maybeShaped"
                (exercise identity
                    ((+) 1)
                    (None
                        :: intKeys (\i -> Some ( i, i * 3 ))
                    )
                )

        _ =
            Debug.log "tagged"
                (exercise identity
                    ((+) 1)
                    (Dot
                        :: intKeys (\i -> Circle (toFloat i / 2))
                        ++ intKeys (\i -> Box { w = i, h = 40 - i })
                    )
                )

        _ =
            Debug.log "record" (exercise identity ((+) 1) (intKeys (\i -> { name = String.fromInt i, size = i })))

        _ =
            Debug.log "tuple" (exercise identity ((+) 1) (intKeys (\i -> ( i, String.fromInt i, i * 2 ))))

        _ =
            Debug.log "maybeTuple" (exercise identity ((+) 1) (Nothing :: intKeys (\i -> Just ( i, i ))))

        _ =
            Debug.log "strings"
                (exercise identity
                    ((+) 1)
                    ([ "literal", "con" ++ "catenated", String.slice 2 9 "xxsliced!yy", String.fromList [ 'l', 'i', 's', 't' ], "" ]
                        ++ intKeys (\i -> String.concat (List.repeat 30 (String.fromInt i)))
                    )
                )

        _ =
            Debug.log "floats" (exercise identity ((+) 1) [ 0.0, 1.5, -2.25, 1 / 0, -1 / 0, 1.0e300, 3.0e-300 ])

        _ =
            Debug.log "wrapperValues" (exercise Id (\(Id n) -> Id (n + 1)) (intKeys String.fromInt))

        byLiteral =
            SeqDict.fromList [ ( "hello world", 1 ), ( String.repeat 50 "ab", 2 ) ]

        _ =
            Debug.log "crossForms"
                [ SeqDict.get ("hello " ++ "world") byLiteral == Just 1
                , SeqDict.get (String.slice 1 12 "_hello world_") byLiteral == Just 1
                , SeqDict.get (String.concat (List.repeat 25 "abab")) byLiteral == Just 2
                , SeqDict.get (String.fromList (String.toList "hello world")) byLiteral == Just 1
                , SeqDict.get -0.0 (SeqDict.fromList [ ( 0.0, 1 ) ]) == Just 1
                ]
    in
    ()
