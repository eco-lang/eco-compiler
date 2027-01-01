module Compiler.Monomorphize.Solver.PolymorphicRecursion exposing
    ( Var, Vertex, Use, Edge, Cycle, growingCycle, edgesOf
    , Opened, open, standIn, uses, message
    , Translate, Answer(..), settleAsked, explain, sameAnswer
    )

{-| Every function is translated once for each type it is used at. An annotated function can be
used, through other functions, at a type larger than its own, and then the set of its
specializations (_specs_) can be without end. This module finds out whether it is.


# The rule

A definition uses another one at a type that is written over the type variables of its own type.
So each type variable of the definition used gets a type, and the variables that stand in it
come from the definition that uses it. This gives a graph. Its vertices are the type variables of
the definitions. There is an edge from each variable in the type to the variable that
gets the type. It is _growing_ when the variable is inside a larger type.

The specs of a program are without end if and only if this graph has a cycle with a growing
edge (`growingCycle`), among the definitions that the program reaches:

  - Around such a cycle a variable gets a type with its old type inside a larger one. So each turn
    needs a spec that is larger than all before.
  - Without one, a type can grow only on the way from one strongly connected part of the graph
    to the next. That is a bounded number of times, so there are finitely many types.

So how often a type has grown says nothing, nor does the order in which the specs are met.


# Other fields of a record

A type variable can stand for the other fields of a record, as `r` in `{ r | x : Int }`. Such a variable
is not one type. It has a type for each field, and the program has finitely many names of
fields. So it has one vertex for each name (`Vertex`). A turn that only adds a field to `r` comes to an
end, since a record has one field of each name. In `{ r | y : Int }` the `y` that `r` can have is
hidden, so no edge comes from it there.


# The edges

The edges are read from the translation itself. A definition is translated once more, with a
_stand-in_ for each type variable: a type that no program can have (`open`). The specs that the
node refers to then show the stand-ins in their types (`uses`). So the edges are those of the
references that a translation makes, at the types that it asks for. Code that the translation
leaves out has none, and a local function that nothing uses is not even in the typed graph
(`Compiler.LocalOpt.Typed.Expression`). A `let` value that nothing uses is there, because Elm works it
out, so its references count. The state such a translation leaves is only read, and then dropped.

  - The stand-in of a variable of numbers is `Int`. Numbers have no parts, so no type can grow
    through such a variable.
  - The stand-in of a variable that stands for the other fields of a record is a record with one
    field that no program can have.
  - A type variable that is not in the definition's type is not in what a spec is made for. It
    has no stand-in and no edge.
  - The lambda sets in the types are not looked at.

Functions of a `let` that call each other are copied within one spec, and the copies can be
without end too. `Translate.translateGroup` applies the same rule to them, with stand-ins for the
type variables that belong to the functions themselves.


# When it is asked

A finite program needs no check: the work loop ends. So `Engine.checkScheduledSpec` asks only
for a global that has got several specs (`settleAsked`). An endless program gets there in every
order, in a clean build and in one that takes specs from the state file. The definitions that
can be on a cycle with the global are looked at, and if no type grows they are never asked for
again.

**In a build that takes specs from the state file** some of them can be without a row in the registry (`Engine.Indexed`). Then
every definition is translated from its source, also one that has its node: that node can refer to specs without a row, and
the references of a new translation all have one (`Engine.enqueueSpec`). If a reference has none all the same, or a
translation fails, the check cannot say whether the specs end (`Unsure`). It never takes that for the end.

When the answer is that the specs are without end, or a watchdog has stopped the loop, the whole
program is looked at from its roots (`explain`). So the message depends on the program alone.


# Graph

@docs Var, Vertex, Use, Edge, Cycle, growingCycle, edgesOf


# Types with stand-ins

@docs Opened, open, standIn, uses, message


# Checking a program

@docs Translate, Answer, settleAsked, explain, sameAnswer

-}

import Array
import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Intern as Intern
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.Stub as Stub
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Monomorphize.Contribution as Contribution
import Compiler.Monomorphize.Solver.Engine as Engine exposing (Failure(..), S)
import Compiler.Monomorphize.Solver.LssInfer as LssInfer
import Compiler.Monomorphize.Solver.Zonk as Zonk
import Data.Graph as Graph
import Dict exposing (Dict)
import Hash
import Kv
import Set exposing (Set)



-- ====== GRAPH ======


{-| A type variable: the name of the definition whose type it is in, and its place among the
variables of that type.
-}
type alias Var =
    ( String, Int )


{-| A vertex of the graph: a type variable, and the name of a field if the variable stands for the
other fields of a record. For any other variable that name is empty.
-}
type alias Vertex =
    ( Var, String )


{-| Says that a use of a definition gives its type variable `to` the type `tipe`, in which the type
variables of the definition around the use have their stand-ins.

If `to` stands for the other fields of a record, `rest` has the names of all fields that the record
has in the use, and `tipe` is a record of those that are left for `to`.

-}
type alias Use =
    { to : Var
    , tipe : Mono.MonoType
    , rest : Maybe (Set String)
    }


{-| Says that `to` gets a type with `from` inside. `growing` is whether `from` is inside a
larger type, and `tipe` is the type that the variable of `to` gets.
-}
type alias Edge =
    { from : Vertex
    , to : Vertex
    , growing : Bool
    , tipe : Mono.MonoType
    }


{-| A cycle with a growing edge: the definitions on it, in the order in which they use each
other, from the least by name, and the growing edge.
-}
type alias Cycle =
    { definitions : List String
    , edge : Edge
    }


{-| Returns a cycle with a growing edge in the graph of the uses, if there is one. Which one it is
depends on the set of uses alone: the one with the least first definition, of these the shortest, and
then the one that is first by its names.
-}
growingCycle : List Use -> Maybe Cycle
growingCycle list =
    let
        edges : List Edge
        edges =
            edgesOf list

        targets : Dict Vertex (Set Vertex)
        targets =
            List.foldl (\e acc -> Dict.update e.from (\old -> Just (Set.insert e.to (Maybe.withDefault Set.empty old))) acc) Dict.empty edges

        vertices : Set Vertex
        vertices =
            List.foldl (\e acc -> Set.insert e.from (Set.insert e.to acc)) Set.empty edges

        parts : Dict Vertex Int
        parts =
            Graph.stronglyConnComp (List.map (\v -> ( v, v, Set.toList (targetsOf v) )) (Set.toList vertices))
                |> List.indexedMap Tuple.pair
                |> List.foldl
                    (\( i, part ) acc ->
                        case part of
                            Graph.AcyclicSCC _ ->
                                acc

                            Graph.CyclicSCC first others ->
                                List.foldl (\v -> Dict.insert v i) acc (first :: others)
                    )
                    Dict.empty

        targetsOf : Vertex -> Set Vertex
        targetsOf v =
            Maybe.withDefault Set.empty (Dict.get v targets)

        inOnePart : Edge -> Bool
        inOnePart e =
            case Dict.get e.from parts of
                Just part ->
                    Dict.get e.to parts == Just part

                Nothing ->
                    False

        cycleOf : Edge -> Cycle
        cycleOf e =
            { definitions = fromLeast (distinct (List.map (\( ( name, _ ), _ ) -> name) (path targetsOf e.to e.from))), edge = e }

        -- The text of the type parts edges between the same variables.
        order : Cycle -> ( ( String, Int ), List String, ( Vertex, Vertex, String ) )
        order c =
            ( ( Maybe.withDefault "" (List.head c.definitions), List.length c.definitions )
            , c.definitions
            , ( c.edge.from, c.edge.to, typeText c.edge.tipe )
            )
    in
    List.filter (\e -> e.growing && inOnePart e) edges
        |> List.map cycleOf
        |> List.sortBy order
        |> List.head


{-| Returns the edges of the uses.
-}
edgesOf : List Use -> List Edge
edgesOf list =
    let
        -- The names of the fields that a variable for the other fields can get in one of the uses.
        -- A field with another name comes from outside, stays as it is and is on no cycle that grows:
        -- an edge that grows leads to a field that is written out, or to a variable for one type.
        names : Set String
        names =
            List.foldl
                (\use acc ->
                    case ( use.rest, use.tipe ) of
                        ( Just _, Mono.MRecord fields ) ->
                            List.foldl Set.insert acc (List.filter (not << isRestField) (Dict.keys fields))

                        _ ->
                            acc
                )
                Set.empty
                list

        edge : Var -> String -> Mono.MonoType -> Bool -> Vertex -> Edge
        edge to field tipe growing from =
            { from = from, to = ( to, field ), growing = growing, tipe = tipe }

        -- The edges to a vertex that gets the type `part` of `tipe`.
        into : Var -> String -> Mono.MonoType -> Mono.MonoType -> List Edge
        into to field tipe part =
            case standsFor part of
                Just var ->
                    [ edge to field tipe False ( var, "" ) ]

                Nothing ->
                    List.map (edge to field tipe True) (Set.toList (verticesIn names part Set.empty))

        ofUse : Use -> List Edge
        ofUse use =
            case ( use.rest, use.tipe ) of
                ( Just written, Mono.MRecord fields ) ->
                    Dict.foldl
                        (\field t acc ->
                            case restOf ( field, Hash.value t ) of
                                Just var ->
                                    List.map (\name -> edge use.to name use.tipe False ( var, name )) (Set.toList (Set.diff names written)) ++ acc

                                Nothing ->
                                    into use.to field use.tipe (Hash.value t) ++ acc
                        )
                        []
                        fields

                _ ->
                    into use.to "" use.tipe use.tipe
    in
    List.concatMap ofUse list


{-| Adds the vertices whose types are in a type. `names` are the names of fields to take for a variable
that stands for the other fields of a record.
-}
verticesIn : Set String -> Mono.MonoType -> Set Vertex -> Set Vertex
verticesIn names t acc =
    case ( standsFor t, t ) of
        ( Just var, _ ) ->
            Set.insert ( var, "" ) acc

        ( Nothing, Mono.MRecord fields ) ->
            Dict.foldl
                (\field f acc1 ->
                    case restOf ( field, Hash.value f ) of
                        Just var ->
                            Set.foldl
                                (\name acc2 ->
                                    if Dict.member name fields then
                                        acc2

                                    else
                                        Set.insert ( var, name ) acc2
                                )
                                acc1
                                names

                        Nothing ->
                            verticesIn names (Hash.value f) acc1
                )
                acc
                fields

        _ ->
            List.foldl (verticesIn names) acc (partsOf t)


{-| Returns the vertices of a shortest way from `start` to `end`, both included.
-}
path : (Vertex -> Set Vertex) -> Vertex -> Vertex -> List Vertex
path targetsOf start end =
    let
        back : Dict Vertex Vertex -> Vertex -> List Vertex -> List Vertex
        back cameFrom v acc =
            if v == start then
                v :: acc

            else
                case Dict.get v cameFrom of
                    Just before ->
                        back cameFrom before (v :: acc)

                    Nothing ->
                        v :: acc

        meet : Vertex -> Vertex -> ( Dict Vertex Vertex, List Vertex ) -> ( Dict Vertex Vertex, List Vertex )
        meet from v ( cameFrom, found ) =
            if v == start || Dict.member v cameFrom then
                ( cameFrom, found )

            else
                ( Dict.insert v from cameFrom, v :: found )

        go : Dict Vertex Vertex -> List Vertex -> List Vertex
        go cameFrom front =
            if List.isEmpty front || List.member end front then
                back cameFrom end []

            else
                case List.foldl (\v acc -> Set.foldl (meet v) acc (targetsOf v)) ( cameFrom, [] ) front of
                    ( cameFrom1, found ) ->
                        go cameFrom1 (List.reverse found)
    in
    go Dict.empty [ start ]


distinct : List String -> List String
distinct names =
    List.foldl
        (\name acc ->
            if List.member name acc then
                acc

            else
                name :: acc
        )
        []
        names
        |> List.reverse


{-| Turns a circle of names so that the least one is first.
-}
fromLeast : List String -> List String
fromLeast names =
    let
        go : List String -> List String -> List String
        go before rest =
            case rest of
                name :: others ->
                    if Just name == List.minimum names then
                        rest ++ List.reverse before

                    else
                        go (name :: before) others

                [] ->
                    names
    in
    go [] names



-- ====== TYPES WITH STAND-INS ======


{-| A definition's name and its type with stand-ins for its type variables. `hasVars` is whether it
has any.
-}
type alias Opened =
    { name : String
    , tipe : Mono.MonoType
    , hasVars : Bool
    }


{-| Returns the type of the definition `name` with a stand-in for each of its type variables,
except those in `known`, which get the type given there. `isNumber` tells the variables of
numbers.
-}
open : (TypeIds.MVarId -> Bool) -> Dict Int Mono.MonoType -> String -> Can.Type TypeIds.MVarId -> Opened
open isNumber known name canType =
    let
        add : ( TypeIds.MVarId, Bool ) -> ( Int, Dict Int Mono.MonoType, Bool ) -> ( Int, Dict Int Mono.MonoType, Bool )
        add ( var, isRest ) ( i, acc, any ) =
            if Dict.member (Id.toComparable var) acc then
                ( i, acc, any )

            else if isNumber var then
                ( i + 1, Dict.insert (Id.toComparable var) Mono.MInt acc, any )

            else
                ( i + 1
                , Dict.insert (Id.toComparable var)
                    (if isRest then
                        Mono.mRecord (Dict.singleton (restField ( name, i )) (standIn ( name, i )))

                     else
                        standIn ( name, i )
                    )
                    acc
                , True
                )

        vars : List ( TypeIds.MVarId, Bool )
        vars =
            List.reverse (variables canType [])

        rests : Dict Int ()
        rests =
            List.foldl
                (\( var, isRest ) acc ->
                    if isRest then
                        Dict.insert (Id.toComparable var) () acc

                    else
                        acc
                )
                Dict.empty
                vars

        ( _, subst, hasVars ) =
            List.foldl (\( var, _ ) -> add ( var, Dict.member (Id.toComparable var) rests )) ( 0, known, False ) vars
    in
    { name = name
    , tipe = Tuple.first (Zonk.canTypeToMonoWithI subst canType Intern.disabled)
    , hasVars = hasVars
    }


{-| Returns the type variables of a type before `acc`, the last one first, each with whether it stands
for the other fields of a record. One can be there more than once.
-}
variables : Can.Type TypeIds.MVarId -> List ( TypeIds.MVarId, Bool ) -> List ( TypeIds.MVarId, Bool )
variables canType acc =
    case canType of
        Can.TVar var ->
            ( var, False ) :: acc

        Can.TLambda _ a b ->
            variables b (variables a acc)

        Can.TType _ _ args ->
            List.foldl variables acc args

        Can.TRecord fields rest ->
            let
                inFields : List ( TypeIds.MVarId, Bool )
                inFields =
                    Dict.foldl (\_ (Can.FieldType _ t) -> variables t) acc fields
            in
            case rest of
                Just var ->
                    ( var, True ) :: inFields

                Nothing ->
                    inFields

        Can.TUnit ->
            acc

        Can.TTuple a b c ->
            List.foldl variables acc (a :: b :: Maybe.withDefault [] (Maybe.map List.singleton c))

        Can.TAlias _ _ _ (Can.Filled inner) ->
            variables inner acc

        Can.TAlias _ _ args (Can.Holey _) ->
            -- The variables of the body are the alias's own.
            List.foldl (\( _, t ) -> variables t) acc args


{-| Returns the type that stands for a type variable. Its home is no module, so it is no type of the
program, and `Unify` takes it for comparable and appendable.
-}
standIn : Var -> Mono.MonoType
standIn ( name, i ) =
    Mono.mCustom ModuleName.standIn (String.fromInt i ++ " " ++ name) []


{-| Returns the name of the one field of the record that stands for the other fields of a record.
-}
restField : Var -> String
restField ( name, i ) =
    "$" ++ String.fromInt i ++ " " ++ name


{-| Tells whether a field is one that `restField` names. No field of a program is named so.
-}
isRestField : String -> Bool
isRestField =
    String.startsWith "$"


{-| Returns the type variable whose other fields a field of a record stands for.
-}
restOf : ( String, Mono.MonoType ) -> Maybe Var
restOf ( field, t ) =
    if isRestField field then
        standsFor t

    else
        Nothing


{-| Returns the type variable that a type stands for.
-}
standsFor : Mono.MonoType -> Maybe Var
standsFor t =
    case t of
        Mono.MCustom home text [] ->
            if home == ModuleName.standIn then
                case String.indexes " " text of
                    at :: _ ->
                        Maybe.map (Tuple.pair (String.dropLeft (at + 1) text)) (String.toInt (String.left at text))

                    [] ->
                        Nothing

            else
                Nothing

        _ ->
            Nothing


{-| Returns what the type variables of the definition `used` get in a use of it at the type `demanded`.
-}
uses : Opened -> Mono.MonoType -> List Use
uses used demanded =
    if used.hasVars then
        bindings used.name used.tipe demanded []

    else
        []


partsOf : Mono.MonoType -> List Mono.MonoType
partsOf t =
    case t of
        Mono.MList e ->
            [ Hash.value e ]

        Mono.MTuple es ->
            List.map Hash.value (Mono.tupleToList es)

        Mono.MRecord fields ->
            List.map Hash.value (Dict.values fields)

        Mono.MCustom _ _ args ->
            List.map Hash.value args

        Mono.MFunction _ args r ->
            List.map Hash.value (args ++ [ r ])

        _ ->
            []


{-| Returns what each type variable of the definition `name` is in `actual`, before `acc`. `opened` is
its type with stand-ins. Where the two types do not have one form nothing is said.
-}
bindings : String -> Mono.MonoType -> Mono.MonoType -> List Use -> List Use
bindings name opened actual acc =
    let
        pairwise : List (Hash.Hashed Mono.MonoType) -> List (Hash.Hashed Mono.MonoType) -> List Use
        pairwise xs ys =
            List.foldl (\( x, y ) -> bindings name (Hash.value x) (Hash.value y)) acc (List.map2 Tuple.pair xs ys)
    in
    case standsFor opened of
        Just (( owner, _ ) as var) ->
            if owner == name then
                { to = var, tipe = actual, rest = Nothing } :: acc

            else
                acc

        Nothing ->
            case ( opened, actual ) of
                ( Mono.MList a, Mono.MList b ) ->
                    pairwise [ a ] [ b ]

                ( Mono.MTuple xs, Mono.MTuple ys ) ->
                    pairwise (Mono.tupleToList xs) (Mono.tupleToList ys)

                ( Mono.MCustom home1 name1 xs, Mono.MCustom home2 name2 ys ) ->
                    if name1 == name2 && home1 == home2 then
                        pairwise xs ys

                    else
                        acc

                ( Mono.MFunction _ (x :: xs) r1, Mono.MFunction _ (y :: ys) r2 ) ->
                    -- The two can have their parameters in other stages.
                    bindings name (Hash.value x) (Hash.value y) acc
                        |> bindings name (functionOf xs (Hash.value r1)) (functionOf ys (Hash.value r2))

                ( Mono.MRecord xs, Mono.MRecord ys ) ->
                    recordBindings name (Dict.map (\_ -> Hash.value) xs) (Dict.map (\_ -> Hash.value) ys) acc

                _ ->
                    acc


functionOf : List (Hash.Hashed Mono.MonoType) -> Mono.MonoType -> Mono.MonoType
functionOf params result =
    if List.isEmpty params then
        result

    else
        Mono.mFunction Mono.topSynth (List.map Hash.value params) result


recordBindings : String -> Dict String Mono.MonoType -> Dict String Mono.MonoType -> List Use -> List Use
recordBindings name opened actual acc =
    Dict.foldl
        (\field t acc1 ->
            case restOf ( field, t ) of
                Just (( owner, _ ) as var) ->
                    if owner == name then
                        { to = var
                        , tipe = Mono.mRecord (Dict.filter (\f _ -> f == field || not (Dict.member f opened)) actual)
                        , rest = Just (Set.fromList (Dict.keys actual))
                        }
                            :: acc1

                    else
                        acc1

                Nothing ->
                    case Dict.get field actual of
                        Just t1 ->
                            bindings name t t1 acc1

                        Nothing ->
                            acc1
        )
        acc
        opened



-- ====== MESSAGE ======


{-| Builds the error message for a cycle. The names are those of functions of a `let` when `inside`
gives the definition that they are in.
-}
message : Maybe String -> Cycle -> String
message inside cycle =
    let
        first : String
        first =
            Maybe.withDefault "" (List.head cycle.definitions)

        subject : String
        subject =
            case inside of
                Just outer ->
                    "the local function " ++ first ++ " in " ++ outer

                Nothing ->
                    first

        -- A name without its package.
        short : String -> String
        short name =
            Maybe.withDefault name (List.head (String.split " (" name))

        letter : Dict Var String
        letter =
            letters cycle.edge.tipe

        own : String
        own =
            Maybe.withDefault "a" (Dict.get (Tuple.first cycle.edge.from) letter)

        grown : String
        grown =
            typeText cycle.edge.tipe
    in
    "polymorphic recursion cannot be monomorphized: "
        ++ subject
        ++ "\n  it calls itself, "
        ++ (case List.drop 1 cycle.definitions of
                [] ->
                    "through other definitions"

                others ->
                    "through " ++ String.join " and " (List.map short others)
           )
        ++ ", at ever larger types."
        ++ (if String.length grown > 200 then
                ""

            else
                "\n  The type grows where "
                    ++ short (Tuple.first (Tuple.first cycle.edge.from))
                    ++ " uses "
                    ++ short (Tuple.first (Tuple.first cycle.edge.to))
                    ++ ": from "
                    ++ own
                    ++ " to "
                    ++ grown
                    ++ "."
           )
        ++ "\n  Eco specializes every function for each type it is used at, so a program like this"
        ++ " has no finite set of specializations. Make the recursion use the same type at each call,"
        ++ " for example by wrapping the growing value in a custom type."


{-| Gives the variables in a type the letters a, b and so on, in the order in which they come in it.
-}
letters : Mono.MonoType -> Dict Var String
letters tipe =
    let
        go : Mono.MonoType -> Dict Var String -> Dict Var String
        go t acc =
            case standsFor t of
                Just var ->
                    if Dict.member var acc then
                        acc

                    else
                        Dict.insert var (letterAt (Dict.size acc)) acc

                Nothing ->
                    List.foldl go acc (partsOf t)

        letterAt : Int -> String
        letterAt i =
            if i < 26 then
                String.fromChar (Char.fromCode (97 + i))

            else
                "a" ++ String.fromInt i
    in
    go tipe Dict.empty


{-| Writes a type as in Elm, with letters for the variables.
-}
typeText : Mono.MonoType -> String
typeText tipe =
    let
        names : Dict Var String
        names =
            letters tipe

        inParens : Bool -> String -> String
        inParens needed text =
            if needed then
                "(" ++ text ++ ")"

            else
                text

        -- `tight` is whether the type is an argument of another one.
        go : Bool -> Mono.MonoType -> String
        go tight t =
            case t of
                Mono.MInt ->
                    "Int"

                Mono.MFloat ->
                    "Float"

                Mono.MBool ->
                    "Bool"

                Mono.MChar ->
                    "Char"

                Mono.MString ->
                    "String"

                Mono.MUnit ->
                    "()"

                Mono.MVar _ _ ->
                    "_"

                Mono.MList e ->
                    inParens tight ("List " ++ go True (Hash.value e))

                Mono.MTuple es ->
                    "( " ++ String.join ", " (List.map (\e -> go False (Hash.value e)) (Mono.tupleToList es)) ++ " )"

                Mono.MRecord fields ->
                    recordText (Dict.toList (Dict.map (\_ -> Hash.value) fields))

                Mono.MCustom _ name args ->
                    case standsFor t of
                        Just var ->
                            Maybe.withDefault "_" (Dict.get var names)

                        Nothing ->
                            inParens (tight && not (List.isEmpty args)) (String.join " " (name :: List.map (\a -> go True (Hash.value a)) args))

                Mono.MFunction _ args r ->
                    inParens tight (String.join " -> " (List.map (\a -> paramText (Hash.value a)) args ++ [ go False (Hash.value r) ]))

        paramText : Mono.MonoType -> String
        paramText t =
            case t of
                Mono.MFunction _ _ _ ->
                    go True t

                _ ->
                    go False t

        recordText : List ( String, Mono.MonoType ) -> String
        recordText fields =
            case List.partition (\( field, _ ) -> isRestField field) fields of
                ( ( _, rest ) :: _, named ) ->
                    if List.isEmpty named then
                        go False rest

                    else
                        "{ " ++ go False rest ++ " | " ++ fieldTexts named ++ " }"

                ( [], [] ) ->
                    "{}"

                ( [], named ) ->
                    "{ " ++ fieldTexts named ++ " }"

        fieldTexts : List ( String, Mono.MonoType ) -> String
        fieldTexts fields =
            String.join ", " (List.map (\( field, t ) -> field ++ " : " ++ go False t) fields)
    in
    go False tipe



-- ====== CHECKING A PROGRAM ======


{-| Makes a spec of a global at a type and translates it, whatever the worklist holds.
-}
type alias Translate =
    Mono.Global -> Mono.MonoType -> S -> Result Failure ( Mono.SpecId, S )


{-| What the check says of the globals that it was asked for.

`Ends` holds the state in which they are settled, with every other global that was looked at on the way: its definition was translated, and each
reference of the translation was followed as far as it can be on the cycle.

`Endless` holds the failure, without the search for the cycle that is named to the user (`explain`).

`Unsure` is for a run in which specs of the state file have no row in the registry (`Engine.Indexed`), when a definition could
not be translated or refers to such a spec. Nothing is settled then. Whoever asks files them, and asks again.

-}
type Answer
    = Ends S
    | Endless Failure
    | Unsure


{-| Decides for each global in `Engine.Growth.asked` whether its specs end. Those that can be on a
cycle with it, and that it leads to, are decided with it.
-}
settleAsked : Translate -> S -> Answer
settleAsked translate s0 =
    let
        growth : Engine.Growth
        growth =
            s0.growth
    in
    case growth.asked of
        [] ->
            Ends s0

        global :: others ->
            let
                -- The bodies of its module are read, by `circleOf` and by the translations.
                s : S
                s =
                    Engine.withModuleOf global s0

                next : S
                next =
                    { s | growth = { growth | asked = others } }
            in
            if Kv.member global growth.settled then
                settleAsked translate next

            else
                let
                    circle : List Mono.Global
                    circle =
                        circleOf global s

                    found : Walk
                    found =
                        visitAll translate (\g -> List.member g circle) (List.filter ((==) global) circle) (startWalk s)
                in
                if found.unsure then
                    Unsure

                else
                    case growingCycle found.uses of
                        Just cycle ->
                            Endless (LimitExceeded (message Nothing cycle))

                        Nothing ->
                            settleAsked translate
                                { next
                                    | growth =
                                        { growth
                                            | asked = others
                                            , settled = Kv.foldUnordered (\g _ -> Kv.insert g ()) (Kv.insert global () growth.settled) found.visited
                                            , decided = growth.decided + 1
                                            , walked = growth.walked + Kv.size found.visited
                                        }
                                }


{-| Tells whether two answers to one question say the same: the same verdict, and for `Ends` the same globals settled and
none left to ask for. The texts of two failures are for the caller to compare (`explain`).
-}
sameAnswer : Answer -> Answer -> Bool
sameAnswer a b =
    let
        settled : S -> List String
        settled s =
            Kv.foldUnordered (\g _ acc -> Registry.prettyGlobal g :: acc) [] s.growth.settled |> List.sort
    in
    case ( a, b ) of
        ( Ends s, Ends t ) ->
            settled s == settled t && List.isEmpty s.growth.asked && List.isEmpty t.growth.asked

        ( Endless _, Endless _ ) ->
            True

        ( Unsure, Unsure ) ->
            True

        _ ->
            False


{-| Returns the failure to report when the loop stopped with `failure`: that of polymorphic recursion
if there is a cycle with a growing edge among the definitions that the roots reach, and `failure`
otherwise. Of several cycles it names the first by name.
-}
explain : Translate -> Failure -> S -> Failure
explain translate failure s =
    case failure of
        LimitExceeded _ ->
            let
                found : Walk
                found =
                    visitAll translate (always True) s.growth.roots (startWalk s)
            in
            case ( growingCycle found.uses, List.sort found.s.growth.local ) of
                ( Just cycle, _ ) ->
                    LimitExceeded (message Nothing cycle)

                ( Nothing, text :: _ ) ->
                    LimitExceeded text

                ( Nothing, [] ) ->
                    failure

        _ ->
            failure


{-| Returns the state for translations whose result is only looked at.
-}
scratch : S -> S
scratch s =
    let
        growth : Engine.Growth
        growth =
            s.growth
    in
    { s | worklist = [], growth = { growth | asked = [], local = [] } }


{-| What the translations with stand-ins found: the uses, the globals visited, and those that the last
one refers to. `unsure` is whether one could not be made, or refers to a spec that has no row in the registry, in a run where the state
file has such specs (`Unsure`). What it refers to is then not in `met`, so the walk can have missed a cycle.
-}
type alias Walk =
    { uses : List Use
    , met : List Mono.Global
    , visited : Kv.Kv Mono.Global ()
    , unsure : Bool
    , s : S
    }


{-| Returns a walk that has not started.
-}
startWalk : S -> Walk
startWalk s =
    { uses = [], met = [], visited = Kv.empty, unsure = False, s = scratch s }


{-| Visits the globals, and those for which `inside` holds of all that they lead to.
-}
visitAll : Translate -> (Mono.Global -> Bool) -> List Mono.Global -> Walk -> Walk
visitAll translate inside pending walk =
    case pending of
        [] ->
            walk

        global :: rest ->
            if Kv.member global walk.visited then
                visitAll translate inside rest walk

            else
                let
                    walk1 : Walk
                    walk1 =
                        visit translate global { walk | visited = Kv.insert global () walk.visited }
                in
                visitAll translate inside (List.filter inside walk1.met ++ rest) walk1


{-| Translates a definition with stand-ins and adds the uses that its references make. A translation that
fails says nothing, unless specs of the state file have no row in the registry: then it can be for that, and the walk is `unsure`.
-}
visit : Translate -> Mono.Global -> Walk -> Walk
visit translate global walk =
    case openedOf global walk.s of
        Nothing ->
            { walk | met = [] }

        Just opened ->
            case translate global opened.tipe walk.s of
                Err _ ->
                    { walk | met = [], unsure = walk.unsure || Engine.anyNotFiled walk.s }

                Ok ( specId, s1 ) ->
                    let
                        aux : Engine.ItemAux
                        aux =
                            s1.itemAux

                        entries : List Engine.Entry
                        entries =
                            case Array.get specId s1.nodes of
                                Just (Just node) ->
                                    List.map (\ref -> Engine.entryOf ref s1) (Contribution.refsInOrder node)

                                _ ->
                                    []

                        refs : List ( Mono.Global, Mono.MonoType )
                        refs =
                            List.filterMap
                                (\entry ->
                                    case entry of
                                        Engine.Filed used demanded ->
                                            Just ( used, demanded )

                                        _ ->
                                            Nothing
                                )
                                entries

                        isNotFiled : Engine.Entry -> Bool
                        isNotFiled entry =
                            case entry of
                                Engine.NotFiled _ ->
                                    True

                                _ ->
                                    False

                        usesOf : ( Mono.Global, Mono.MonoType ) -> List Use
                        usesOf ( used, demanded ) =
                            if opened.hasVars then
                                case openedOf used s1 of
                                    Just usedOpened ->
                                        uses usedOpened demanded

                                    Nothing ->
                                        []

                            else
                                []
                    in
                    { walk
                        | uses = List.foldl (\ref acc -> usesOf ref ++ acc) walk.uses refs
                        , met = List.map Tuple.first refs
                        , unsure = walk.unsure || List.any isNotFiled entries
                        , s = { s1 | worklist = [], itemAux = { aux | pendingFailure = Nothing } }
                    }


{-| Returns the type of a definition with stand-ins, or `Nothing` for a global that is no definition
with a body, such as a constructor or a port. Those refer to nothing.
-}
openedOf : Mono.Global -> S -> Maybe Opened
openedOf global s =
    let
        opened : Can.Type TypeIds.MVarId -> Maybe Opened
        opened canType =
            Just (open (\var -> Engine.classOf var s.env == Just Vars.Number) Dict.empty (Registry.prettyGlobal global) canType)

        ofNode : TOpt.Node TypeIds.MVarId -> Maybe Opened
        ofNode node =
            case ( node, global ) of
                ( TOpt.Define _ _ meta, _ ) ->
                    opened meta.tipe

                ( TOpt.TrackedDefine _ _ _ meta, _ ) ->
                    opened meta.tipe

                ( TOpt.Cycle _ values functions _, Mono.Global _ name ) ->
                    (List.map (\( n, e ) -> ( n, TOpt.typeOf e )) values ++ List.map typeOfDef functions)
                        |> List.filter (\( n, _ ) -> n == name)
                        |> List.head
                        |> Maybe.andThen (\( _, t ) -> opened t)

                ( TOpt.Link target, _ ) ->
                    Maybe.andThen ofSlot (Engine.slotOf target s.env)

                _ ->
                    Nothing

        ofSlot : Engine.Slot -> Maybe Opened
        ofSlot slot =
            case ( slot, global ) of
                ( Engine.There node, _ ) ->
                    ofNode node

                ( Engine.NotDecoded (Stub.Body definition), _ ) ->
                    opened definition.tipe

                ( Engine.NotDecoded (Stub.Group cycle), Mono.Global _ name ) ->
                    List.filter (\member -> member.name == name) (cycle.values ++ cycle.functions)
                        |> List.head
                        |> Maybe.andThen (\member -> opened member.tipe)

                _ ->
                    Nothing
    in
    case global of
        Mono.Global home name ->
            Maybe.andThen ofSlot (Engine.slotOf (TOpt.Global home name) s.env)

        Mono.Accessor _ ->
            Nothing


typeOfDef : TOpt.Def TypeIds.MVarId -> ( String, Can.Type TypeIds.MVarId )
typeOfDef def =
    case def of
        TOpt.Def _ name _ t ->
            ( name, t )

        TOpt.TailDef _ name _ _ t _ ->
            ( name, t )


{-| Returns the globals that can be on a cycle of references with `global`: those that lead to it among
those that it leads to, by the names in the definitions. A name can be in code that the translation
leaves out, so these are not all on a cycle of the program. All of them are in its module, because
modules do not import each other in a circle.
-}
circleOf : Mono.Global -> S -> List Mono.Global
circleOf global s =
    case global of
        Mono.Accessor _ ->
            []

        Mono.Global home name ->
            let
                start : TOpt.Global
                start =
                    TOpt.Global home name

                refsOf : TOpt.Global -> List TOpt.Global
                refsOf g =
                    case Engine.nodeOf g s.env of
                        Just node ->
                            List.filter (\(TOpt.Global h _) -> h == home) (Dict.values (LssInfer.globalsOfNode node))

                        Nothing ->
                            []

                reach : List TOpt.Global -> Dict String ( TOpt.Global, List String ) -> Dict String ( TOpt.Global, List String )
                reach pending acc =
                    case pending of
                        [] ->
                            acc

                        g :: rest ->
                            if Dict.member (TOpt.toComparableGlobal g) acc then
                                reach rest acc

                            else
                                let
                                    refs : List TOpt.Global
                                    refs =
                                        refsOf g
                                in
                                reach (refs ++ rest) (Dict.insert (TOpt.toComparableGlobal g) ( g, List.map TOpt.toComparableGlobal refs ) acc)

                reached : Dict String ( TOpt.Global, List String )
                reached =
                    reach [ start ] Dict.empty
            in
            Graph.stronglyConnComp (List.map (\( key, ( g, refs ) ) -> ( g, key, refs )) (Dict.toList reached))
                |> List.concatMap
                    (\part ->
                        case part of
                            Graph.AcyclicSCC _ ->
                                []

                            Graph.CyclicSCC g others ->
                                if List.member start (g :: others) then
                                    List.map (\(TOpt.Global h n) -> Mono.Global h n) (g :: others)

                                else
                                    []
                    )
