module Compiler.Monomorphize.ValidateForms exposing (validate, check)

{-| The same value must be held in the same form wherever it is used. Most values of a
custom type are pointers to a heap object of a constructor, but a type can be given a
cheaper form (`Compiler.MonoOpt.RepresentationChoice`): it can be nullable or a tagged
union, or its one constructor can be left out. If one place builds a value in one form and
another reads it in a different one, the program gets wrong data, and nothing reports it.

`validate` looks at a graph whose forms are chosen, and follows each value from where it is
made to where it is used. At each such step the graph has a type on both sides. The two may
differ, but a value must have the same form under both, and so must its parts.

The choice of the forms rests on `Compiler.Monomorphize.RepresentationMeets`, which lists the
places where one value has two types. A place that the list leaves out can give a wrong choice,
so this module does not use it. It has a case for every kind of expression, path and node, with
no case for "any other", so that a kind added later does not go unchecked.

What is not checked:

  - the arguments and the result of a kernel function, and the values of a port or of the
    flags, whose forms `Compiler.MonoOpt.KernelVisible` is about;
  - a value that is only moved by a kernel function, where its type is a variable
    (`Compiler.IR.Kernel.Visibility`);
  - whether a part is held raw or boxed, which `Compiler.Monomorphize.ValidateLayout` and
    `RepresentationMeets.validate` check.

@docs validate, check

-}

import Array
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Kernel.Visibility as Visibility
import Compiler.IR.Mono as Mono
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash
import Set


{-| What the checks of one node need.

`env` has the type of each local variable in scope.

-}
type alias Ctx =
    { graph : Mono.MonoGraph
    , spec : Int
    , env : Dict String Mono.MonoType
    }


{-| A fault: a message without the node it was found in.
-}
type alias Faults =
    List String


{-| Returns one message for each fault found in `graph`, at most 50, or an empty list when
there is none. The same fault found twice in one node is given once.
-}
validate : Mono.MonoGraph -> List String
validate ((Mono.MonoGraph g) as graph) =
    Array.toIndexedList g.nodes
        |> List.concatMap
            (\( spec, maybeNode ) ->
                case maybeNode of
                    Just node ->
                        checkNode { graph = graph, spec = spec, env = Dict.empty } node []
                            |> Set.fromList
                            |> Set.toList
                            |> List.map (\fault -> "one value, two forms (spec " ++ String.fromInt spec ++ ") " ++ fault)

                    Nothing ->
                        []
            )
        |> List.take 50


{-| Returns `graph` unchanged, or `Err` with the faults that `validate` finds. `place` names
the place of the check in the pipeline, for the message.
-}
check : String -> Mono.MonoGraph -> Result String Mono.MonoGraph
check place graph =
    case validate graph of
        [] ->
            Ok graph

        faults ->
            Err ("ECO_VALIDATE_REPR: " ++ place ++ ": " ++ String.fromInt (List.length faults) ++ " representation faults\n" ++ String.join "\n" faults)



-- ====== FORMS ======


{-| How a value of a type is held, as far as the type itself says.

  - `Plain`: as every value of such a type is by default.
  - `Nullable` and `Tagged`: as the tables of `Mono.ReprInfo` describe.

-}
type Form
    = Plain
    | Nullable Mono.NullableInfo
    | Tagged (List ( String, Mono.TagForm ))


formOf : Mono.MonoGraph -> Mono.MonoType -> Form
formOf (Mono.MonoGraph g) t =
    case t of
        Mono.MCustom _ _ _ ->
            case ( Mono.layoutMapGet t g.repr.nullable, Mono.layoutMapGet t g.repr.tagged ) of
                ( Just info, _ ) ->
                    Nullable info

                ( Nothing, Just forms ) ->
                    Tagged forms

                ( Nothing, Nothing ) ->
                    Plain

        _ ->
            Plain


{-| Adds a fault to `acc` for each place where a value of type `a` and one of type `b` are
held in different forms, in the value itself or in a part of it.

A type variable stands for a value that is only passed on, so it goes with any type in its
plain form. The parts of a value under a type variable are not seen through it.

-}
same : Ctx -> String -> Mono.MonoType -> Mono.MonoType -> Faults -> Faults
same ctx place a b acc =
    if Mono.eqKeyLayout a b then
        acc

    else
        let
            fault : String -> Faults
            fault why =
                (place ++ ": " ++ why ++ ": " ++ Mono.toComparableLayoutType a ++ " and " ++ Mono.toComparableLayoutType b) :: acc

            parts : List (Hash.Hashed Mono.MonoType) -> List (Hash.Hashed Mono.MonoType) -> Faults -> Faults
            parts xs ys acc1 =
                List.foldl (\( x, y ) -> same ctx place (Hash.value x) (Hash.value y))
                    acc1
                    (List.map2 Tuple.pair xs ys)

            withUnknown : Mono.MonoType -> Faults
            withUnknown known =
                if formOf ctx.graph known == Plain then
                    acc

                else
                    fault "a type with a form of its own and an unknown type"
        in
        case ( a, b ) of
            ( Mono.MVar _ _, _ ) ->
                withUnknown b

            ( _, Mono.MVar _ _ ) ->
                withUnknown a

            ( Mono.MList x, Mono.MList y ) ->
                parts [ x ] [ y ] acc

            ( Mono.MTuple xs, Mono.MTuple ys ) ->
                parts (Mono.tupleToList xs) (Mono.tupleToList ys) acc

            ( Mono.MRecord xs, Mono.MRecord ys ) ->
                if Dict.keys xs == Dict.keys ys then
                    parts (Dict.values xs) (Dict.values ys) acc

                else
                    fault "records with different fields"

            ( Mono.MCustom home1 name1 xs, Mono.MCustom home2 name2 ys ) ->
                if home1 /= home2 || name1 /= name2 then
                    if kernelOwned home1 name1 && kernelOwned home2 name2 then
                        -- One kernel function can be behind functions of two such types, as `Http.pair` is.
                        acc

                    else
                        fault "different types"

                else if formOf ctx.graph a /= formOf ctx.graph b then
                    fault "different forms of one type"

                else
                    parts xs ys acc

            ( Mono.MFunction _ _ _, Mono.MFunction _ _ _ ) ->
                let
                    ( params1, result1 ) =
                        Mono.decomposeFunctionType a

                    ( params2, result2 ) =
                        Mono.decomposeFunctionType b
                in
                if List.length params1 == List.length params2 then
                    List.foldl (\( x, y ) -> same ctx place x y) (same ctx place result1 result2 acc) (List.map2 Tuple.pair params1 params2)

                else
                    -- One of the two ends in a type variable that stands for a function.
                    List.foldl (\( x, y ) -> same ctx place x y) acc (List.map2 Tuple.pair params1 params2)

            _ ->
                fault "different types"



kernelOwned : ModuleName.Canonical -> String -> Bool
kernelOwned home name =
    Visibility.isKernelOwned (ModuleName.toComparableCanonical home) name



-- ====== NODES ======


checkNode : Ctx -> Mono.MonoNode -> Faults -> Faults
checkNode ctx node acc =
    case node of
        Mono.MonoDefine expr t ->
            same ctx "definition" (Mono.typeOf expr) t (checkExpr ctx expr acc)

        Mono.MonoTailFunc params body t ->
            function ctx "tail-recursive function" params (Mono.typeOf body) t (checkExpr (bindAll params ctx) body acc)

        Mono.MonoCtor _ shape t ->
            fieldsOfCtor ctx shape t acc

        Mono.MonoEnum _ _ _ _ ->
            acc

        Mono.MonoExtern _ ->
            acc

        Mono.MonoManagerLeaf _ _ ->
            acc

        Mono.MonoPortIncoming expr _ ->
            checkExpr ctx expr acc

        Mono.MonoPortOutgoing expr _ ->
            checkExpr ctx expr acc


{-| Compares the parameters and the result of a function with its type `t`, by position over
all its stages.
-}
function : Ctx -> String -> List ( String, Mono.MonoType ) -> Mono.MonoType -> Mono.MonoType -> Faults -> Faults
function ctx place params result t acc =
    same ctx place (Mono.mFunction Mono.topSynth (List.map Tuple.second params) result) t acc


{-| Compares the fields that a constructor's node has with those that the graph's table of
shapes has for its type, from which the code of a `case` reads them.
-}
fieldsOfCtor : Ctx -> Mono.CtorShape -> Mono.MonoType -> Faults -> Faults
fieldsOfCtor ctx shape t acc =
    case shapeOf ctx t shape.name of
        Just known ->
            List.foldl (\( x, y ) -> same ctx ("constructor " ++ shape.name) x y) acc (List.map2 Tuple.pair shape.fieldTypes known.fieldTypes)

        Nothing ->
            acc


{-| Returns the shape that the graph's table has for the constructor `name` of the type `t`.
-}
shapeOf : Ctx -> Mono.MonoType -> String -> Maybe Mono.CtorShape
shapeOf ctx t name =
    let
        (Mono.MonoGraph g) =
            ctx.graph
    in
    Mono.layoutMapGet t g.ctorShapes
        |> Maybe.andThen (List.filter (\shape -> shape.name == name) >> List.head)


bind : String -> Mono.MonoType -> Ctx -> Ctx
bind name t ctx =
    { ctx | env = Dict.insert name t ctx.env }


bindAll : List ( String, Mono.MonoType ) -> Ctx -> Ctx
bindAll params ctx =
    { ctx | env = List.foldl (\( name, t ) -> Dict.insert name t) ctx.env params }



-- ====== EXPRESSIONS ======


checkExpr : Ctx -> Mono.MonoExpr -> Faults -> Faults
checkExpr ctx expr acc =
    case expr of
        Mono.MonoLiteral _ _ ->
            acc

        Mono.MonoUnit ->
            acc

        Mono.MonoVarLocal name t ->
            local ctx name t acc

        Mono.MonoVarGlobal _ specId t ->
            global ctx specId t acc

        Mono.MonoVarKernel _ _ _ _ _ ->
            acc

        Mono.MonoAccessorValue _ name t ->
            case Mono.decomposeFunctionType t of
                ( (Mono.MRecord fields) :: rest, result ) ->
                    fieldOf ctx "accessor" fields name (functionOf rest result) acc

                _ ->
                    acc

        Mono.MonoList _ items t ->
            case t of
                Mono.MList element ->
                    List.foldl (\item -> into ctx "list element" item (Hash.value element)) acc items

                _ ->
                    checkAll ctx items ("list: not a list type: " ++ Mono.toComparableLayoutType t) acc

        Mono.MonoTupleCreate _ elements t ->
            case t of
                Mono.MTuple slots ->
                    List.foldl (\( element, slot ) -> into ctx "tuple" element (Hash.value slot))
                        acc
                        (List.map2 Tuple.pair (Mono.tupleToList elements) (Mono.tupleToList slots))

                _ ->
                    checkAll ctx (Mono.tupleToList elements) ("tuple: not a tuple type: " ++ Mono.toComparableLayoutType t) acc

        Mono.MonoRecordCreate fields t ->
            case t of
                Mono.MRecord types ->
                    List.foldl (\( name, value ) -> fieldOf ctx "record" types name (Mono.typeOf value) >> checkExpr ctx value) acc fields

                _ ->
                    checkAll ctx (List.map Tuple.second fields) ("record: not a record type: " ++ Mono.toComparableLayoutType t) acc

        Mono.MonoRecordAccess record name t ->
            case Mono.typeOf record of
                Mono.MRecord types ->
                    checkExpr ctx record (fieldOf ctx "record access" types name t acc)

                other ->
                    checkAll ctx [ record ] ("record access: not a record type: " ++ Mono.toComparableLayoutType other) acc

        Mono.MonoRecordUpdate record updates t ->
            case t of
                Mono.MRecord types ->
                    List.foldl (\( name, value ) -> fieldOf ctx "record update" types name (Mono.typeOf value) >> checkExpr ctx value)
                        (into ctx "updated record" record t acc)
                        updates

                _ ->
                    checkAll ctx (record :: List.map Tuple.second updates) ("record update: not a record type: " ++ Mono.toComparableLayoutType t) acc

        Mono.MonoClosure info body t ->
            let
                inside : Ctx
                inside =
                    bindAll (List.map (\( name, value, _ ) -> ( name, Mono.typeOf value )) info.captures ++ info.params) ctx
            in
            List.foldl (\( _, value, _ ) -> checkExpr ctx value) acc info.captures
                |> function ctx "function" info.params (Mono.typeOf body) t
                |> checkExpr inside body

        Mono.MonoCall _ (Mono.MonoVarKernel _ _ _ _ _) args _ _ ->
            List.foldl (checkExpr ctx) acc args

        Mono.MonoCall _ callee args t _ ->
            let
                calleeType : Mono.MonoType
                calleeType =
                    Mono.typeOf callee

                ( params, result ) =
                    Mono.decomposeFunctionType calleeType
            in
            if List.length params < List.length args then
                case result of
                    Mono.MVar _ _ ->
                        -- What the function returns is a function, as the type of a crash can say.
                        List.foldl (\( arg, param ) -> into ctx "argument" arg param) (checkExpr ctx callee acc) (List.map2 Tuple.pair args params)
                            |> (\faults -> List.foldl (checkExpr ctx) faults (List.drop (List.length params) args))

                    _ ->
                        checkAll ctx (callee :: args) ("call: more arguments than the type of the function has: " ++ Mono.toComparableLayoutType calleeType) acc

            else
                List.foldl (\( arg, param ) -> into ctx "argument" arg param) acc (List.map2 Tuple.pair args params)
                    |> same ctx "result of a call" (Mono.peelArgs (List.length args) calleeType) t
                    |> checkExpr ctx callee

        Mono.MonoTailCall _ args _ ->
            -- Each argument has the name of the parameter it becomes.
            List.foldl (\( name, value ) -> local ctx name (Mono.typeOf value) >> checkExpr ctx value) acc args

        Mono.MonoIf branches final t ->
            List.foldl (\( condition, value ) -> checkExpr ctx condition >> into ctx "if" value t) (into ctx "else" final t acc) branches

        Mono.MonoLet ((Mono.MonoDef _ value) as def) body t ->
            let
                inside : Ctx
                inside =
                    bindDefs def body ctx
            in
            checkExpr inside value acc
                |> into inside "body of a let" body t

        Mono.MonoLet ((Mono.MonoTailDef _ params value) as def) body t ->
            let
                inside : Ctx
                inside =
                    bindDefs def body ctx
            in
            checkExpr (bindAll params inside) value acc
                |> into inside "body of a let" body t

        Mono.MonoDestruct (Mono.MonoDestructor name path bound) body t ->
            same ctx "destructured value" (Mono.getMonoPathType path) bound (checkPath ctx path acc)
                |> into (bind name bound ctx) "body of a destructuring" body (resultOf t (Mono.typeOf body))

        Mono.MonoCase _ _ decider jumps t ->
            List.foldl (\( _, value ) -> into ctx "branch" value t) (checkDecider ctx t decider acc) jumps


{-| Returns `ctx` with the name of `def` bound, and the names defined next in `body`, the
expression that `def` is in scope in. Functions that call each other are a chain of `let`s, in
which an earlier one can name a later one. A name that is in scope already keeps its type until its
own `let` is reached.
-}
bindDefs : Mono.MonoDef -> Mono.MonoExpr -> Ctx -> Ctx
bindDefs def body ctx =
    let
        later : Mono.MonoExpr -> Dict String Mono.MonoType -> Dict String Mono.MonoType
        later expr env =
            case expr of
                Mono.MonoLet next rest _ ->
                    let
                        ( name, t ) =
                            boundBy next
                    in
                    later rest
                        (if Dict.member name env then
                            env

                         else
                            Dict.insert name t env
                        )

                Mono.MonoDestruct _ rest _ ->
                    later rest env

                _ ->
                    env

        ( defined, type_ ) =
            boundBy def
    in
    { ctx | env = later body (Dict.insert defined type_ ctx.env) }


{-| Returns the name that a definition binds, with its type.
-}
boundBy : Mono.MonoDef -> ( String, Mono.MonoType )
boundBy def =
    case def of
        Mono.MonoDef name value ->
            ( name, Mono.typeOf value )

        Mono.MonoTailDef name params value ->
            ( name, Mono.mFunction Mono.topSynth (List.map Tuple.second params) (Mono.typeOf value) )


{-| Returns the type to compare with `body`, the type of the expression that a destructuring
labelled `label` is around. Where a function takes apart its first argument and has an alias of a
function type as its result, the label can be that alias, though the body is what the function
returns after its last argument.
-}
resultOf : Mono.MonoType -> Mono.MonoType -> Mono.MonoType
resultOf label body =
    case ( label, body ) of
        ( Mono.MFunction _ _ _, Mono.MFunction _ _ _ ) ->
            label

        ( Mono.MFunction _ _ _, _ ) ->
            Tuple.second (Mono.decomposeFunctionType label)

        _ ->
            label


{-| Adds the faults inside `expr`, and those of its value where a value of type `t` is wanted.
-}
into : Ctx -> String -> Mono.MonoExpr -> Mono.MonoType -> Faults -> Faults
into ctx place expr t acc =
    checkExpr ctx expr (same ctx place (movedType expr t) t acc)


{-| Returns the type of `expr` where a value of type `t` is wanted. A kernel function that only
moves some of its values has type variables for them (`global`), and gets the types that `t` has
there.
-}
movedType : Mono.MonoExpr -> Mono.MonoType -> Mono.MonoType
movedType expr t =
    case expr of
        Mono.MonoVarKernel _ _ home name own ->
            if Dict.member ( home, name ) Visibility.kernelUse then
                fill own t

            else
                own

        _ ->
            Mono.typeOf expr


{-| Adds the fault `fault`, and those inside `exprs`.
-}
checkAll : Ctx -> List Mono.MonoExpr -> String -> Faults -> Faults
checkAll ctx exprs fault acc =
    List.foldl (checkExpr ctx) (fault :: acc) exprs


functionOf : List Mono.MonoType -> Mono.MonoType -> Mono.MonoType
functionOf params result =
    if List.isEmpty params then
        result

    else
        Mono.mFunction Mono.topSynth params result


{-| Compares the type `t` that a local variable has at some place with the one it was bound at.
-}
local : Ctx -> String -> Mono.MonoType -> Faults -> Faults
local ctx name t acc =
    case Dict.get name ctx.env of
        Just bound ->
            same ctx "local variable" bound t acc

        Nothing ->
            ("local variable: not bound: " ++ name) :: acc


{-| Compares the type of the field `name` in `fields` with `t`.
-}
fieldOf : Ctx -> String -> Dict String (Hash.Hashed Mono.MonoType) -> String -> Mono.MonoType -> Faults -> Faults
fieldOf ctx place fields name t acc =
    case Dict.get name fields of
        Just field ->
            same ctx place (Hash.value field) t acc

        Nothing ->
            (place ++ ": the type has no field " ++ name) :: acc


{-| Compares the type `t` that a global has at a use with that of its node.

A node that only stands for a kernel function (`kernelOf`) which moves its values, and does not
look at them, can have a type variable where the use has any type.

-}
global : Ctx -> Mono.SpecId -> Mono.MonoType -> Faults -> Faults
global ctx specId t acc =
    let
        (Mono.MonoGraph g) =
            ctx.graph

        place : String
        place =
            "use of spec " ++ String.fromInt specId
    in
    case Array.get specId g.nodes |> Maybe.andThen identity of
        Just (Mono.MonoCtor _ shape result) ->
            same ctx place (functionOf shape.fieldTypes result) t acc

        Just node ->
            case kernelOf node of
                Just ( home, name ) ->
                    if Dict.member ( home, name ) Visibility.kernelUse then
                        same ctx place (fill (Mono.nodeType node) t) t acc

                    else
                        same ctx place (Mono.nodeType node) t acc

                Nothing ->
                    same ctx place (Mono.nodeType node) t acc

        Nothing ->
            (place ++ ": no such node") :: acc


{-| Returns the home and name of the kernel function that a node stands for: one whose body is that
function, or a function that gives it its own arguments, in their order, and does nothing else.
-}
kernelOf : Mono.MonoNode -> Maybe ( String, String )
kernelOf node =
    case node of
        Mono.MonoDefine (Mono.MonoVarKernel _ _ home name _) _ ->
            Just ( home, name )

        Mono.MonoDefine (Mono.MonoClosure info (Mono.MonoCall _ (Mono.MonoVarKernel _ _ home name _) args _ _) _) _ ->
            if List.map Just (List.map Tuple.first info.params) == List.map localName args then
                Just ( home, name )

            else
                Nothing

        _ ->
            Nothing


localName : Mono.MonoExpr -> Maybe String
localName expr =
    case expr of
        Mono.MonoVarLocal name _ ->
            Just name

        _ ->
            Nothing


{-| Returns `t` with each type variable in it replaced by what `known` has at that place.
-}
fill : Mono.MonoType -> Mono.MonoType -> Mono.MonoType
fill t known =
    let
        part : Hash.Hashed Mono.MonoType -> Hash.Hashed Mono.MonoType -> Mono.MonoType
        part x y =
            fill (Hash.value x) (Hash.value y)
    in
    case ( t, known ) of
        ( Mono.MVar _ _, _ ) ->
            known

        ( Mono.MList x, Mono.MList y ) ->
            Mono.mList (part x y)

        ( Mono.MTuple xs, Mono.MTuple ys ) ->
            Mono.tupleMap2 part xs ys |> Maybe.map Mono.mTuple |> Maybe.withDefault t

        ( Mono.MRecord xs, Mono.MRecord ys ) ->
            if Dict.keys xs == Dict.keys ys then
                Mono.mRecord (Dict.map (\name x -> Dict.get name ys |> Maybe.map (part x) |> Maybe.withDefault (Hash.value x)) xs)

            else
                t

        ( Mono.MCustom home name xs, Mono.MCustom home2 name2 ys ) ->
            if home == home2 && name == name2 && List.length xs == List.length ys then
                Mono.mCustom home name (List.map2 part xs ys)

            else
                t

        ( Mono.MFunction anno _ _, Mono.MFunction _ _ _ ) ->
            -- One stage for each argument, as the solver writes function types. The key of a type that has the
            -- function in it, as `Maybe (Int -> Int -> Int)`, depends on the stages.
            Maybe.map2
                (\( param1, rest1 ) ( param2, rest2 ) -> Mono.mFunction anno [ fill param1 param2 ] (fill rest1 rest2))
                (Mono.afterOneArgument t)
                (Mono.afterOneArgument known)
                |> Maybe.withDefault t

        _ ->
            t



-- ====== PATHS ======


{-| Compares, at each step of a path, the type of what the step reads with the type that the
value it reads from has there.
-}
checkPath : Ctx -> Mono.MonoPath -> Faults -> Faults
checkPath ctx path acc =
    case path of
        Mono.MonoRoot name t ->
            local ctx name t acc

        Mono.MonoIndex index kind t inner ->
            checkPath ctx inner (index_ ctx index kind (Mono.getMonoPathType inner) t acc)

        Mono.MonoField name t inner ->
            checkPath ctx inner <|
                case Mono.getMonoPathType inner of
                    Mono.MRecord fields ->
                        fieldOf ctx "path" fields name t acc

                    other ->
                        ("path: not a record type: " ++ Mono.toComparableLayoutType other) :: acc

        Mono.MonoUnbox t inner ->
            checkPath ctx inner (unbox ctx (Mono.getMonoPathType inner) t acc)


{-| Does for a path of a decision tree what `checkPath` does.
-}
checkDtPath : Ctx -> Mono.MonoDtPath -> Faults -> Faults
checkDtPath ctx path acc =
    case path of
        Mono.DtRoot name t ->
            local ctx name t acc

        Mono.DtIndex index kind t inner ->
            checkDtPath ctx inner (index_ ctx index kind (Mono.dtPathType inner) t acc)

        Mono.DtUnbox t inner ->
            checkDtPath ctx inner (unbox ctx (Mono.dtPathType inner) t acc)


{-| Compares `t` with the type of what is at `index` of a value of the type `container`.
-}
index_ : Ctx -> Int -> Mono.ContainerKind -> Mono.MonoType -> Mono.MonoType -> Faults -> Faults
index_ ctx index kind container t acc =
    let
        at : List Mono.MonoType -> Faults
        at types =
            case List.head (List.drop index types) of
                Just part ->
                    same ctx "path" part t acc

                Nothing ->
                    ("path: nothing at " ++ String.fromInt index ++ " of " ++ Mono.toComparableLayoutType container) :: acc
    in
    case ( kind, container ) of
        ( Mono.ListContainer, Mono.MList element ) ->
            if index == 0 then
                same ctx "path" (Hash.value element) t acc

            else
                same ctx "path" container t acc

        ( Mono.Tuple2Container, Mono.MTuple slots ) ->
            at (List.map Hash.value (Mono.tupleToList slots))

        ( Mono.Tuple3Container, Mono.MTuple slots ) ->
            at (List.map Hash.value (Mono.tupleToList slots))

        ( Mono.CustomContainer name, Mono.MCustom _ _ _ ) ->
            case shapeOf ctx container name of
                Just shape ->
                    at shape.fieldTypes

                Nothing ->
                    ("path: no shape of " ++ name ++ " of " ++ Mono.toComparableLayoutType container) :: acc

        _ ->
            ("path: not such a container: " ++ Mono.toComparableLayoutType container) :: acc


{-| Compares `t` with the type of the one field of the wrapper type `container`.
-}
unbox : Ctx -> Mono.MonoType -> Mono.MonoType -> Faults -> Faults
unbox ctx container t acc =
    let
        (Mono.MonoGraph g) =
            ctx.graph
    in
    case Maybe.map (List.map .fieldTypes) (Mono.layoutMapGet container g.ctorShapes) of
        Just [ [ field ] ] ->
            same ctx "path" field t acc

        _ ->
            ("path: not a wrapper type: " ++ Mono.toComparableLayoutType container) :: acc


{-| Adds the faults of the paths tested in a decision tree, and those of the branches held in
it, whose values are of type `t`.
-}
checkDecider : Ctx -> Mono.MonoType -> Mono.Decider Mono.MonoChoice -> Faults -> Faults
checkDecider ctx t decider acc =
    case decider of
        Mono.Leaf (Mono.Inline value) ->
            into ctx "branch" value t acc

        Mono.Leaf (Mono.Jump _) ->
            acc

        Mono.Chain tests success failure ->
            NE.foldr (\( path, _ ) -> checkDtPath ctx path) acc tests
                |> checkDecider ctx t success
                |> checkDecider ctx t failure

        Mono.FanOut path edges fallback ->
            NE.foldr (\( _, sub ) -> checkDecider ctx t sub) (checkDtPath ctx path acc) edges
                |> checkDecider ctx t fallback
