module Compiler.Monomorphize.ValidateFormsTest exposing (suite)

{-| `ValidateForms` is what notices when one place builds a value in one form and another
reads it in a different one. If it missed a kind of place, a mistake in the choice of the forms
would give wrong data without a word.

The tests use graphs built by hand. A function has a parameter `known` of type `Maybe String`, and
its body puts `known` in a place of type `Maybe a`, for an unknown `a`. They establish:

  - When only `Maybe String` is nullable, there is one fault, and it names the place. This is so for
    an element of a list, of a tuple and of a record, an updated field, a branch of an `if` and of a
    `case`, the body of a `let`, an argument and the result of a call, an argument of a tail call,
    a field read from a record and a value that is taken apart.
  - When neither type is nullable, none of these places has a fault.
  - A use of a kernel function that only moves its values has no fault, whether its node is the
    kernel function itself or a function that passes its arguments on. A use of an unknown kernel
    function has one.
  - The same use has no fault when the node has the types of the use in place of variables, and the
    values hold a function of two arguments, as `Maybe (Int -> Int -> Int)` does.
  - Of two functions defined one after the other, the first can use the second.
  - A variable that is not bound is a fault.

The compiler as a whole is checked by `TestLogic.TestPipeline`, which runs `ValidateForms` on
every program it compiles.

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Core.TypeIds as TypeIds
import Data.BitSet as BitSet
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Registry as Registry
import Compiler.Monomorphize.ValidateForms as ValidateForms
import Dict
import Expect
import Test exposing (Test, describe, test)


{-| The type `Maybe String`, or `Maybe` of another type.
-}
maybe : Mono.MonoType -> Mono.MonoType
maybe t =
    Mono.mCustom ModuleName.maybe "Maybe" [ t ]


known : Mono.MonoType
known =
    maybe Mono.MString


unknown : Mono.MonoType
unknown =
    maybe (Mono.MVar TypeIds.firstMVarId Mono.CEcoValue)


{-| The parameter `known`.
-}
value : Mono.MonoExpr
value =
    Mono.MonoVarLocal "known" known


{-| The parameter `other`, of the type `Maybe a`.
-}
other : Mono.MonoExpr
other =
    Mono.MonoVarLocal "other" unknown


recordOf : Mono.MonoType -> Mono.MonoType
recordOf t =
    Mono.mRecord (Dict.fromList [ ( "field", t ) ])


functionOf : Mono.MonoType -> Mono.MonoType -> Mono.MonoType
functionOf arg result =
    Mono.mFunction Mono.topSynth [ arg ] result


call : Mono.MonoType -> Mono.MonoType -> Mono.MonoExpr -> Mono.MonoType -> Mono.MonoExpr
call param result arg t =
    Mono.MonoCall A.zero (Mono.MonoVarLocal "f" (functionOf param result)) [ arg ] t Mono.defaultCallInfo


{-| Each kind of place, by the name that the fault should have, with a body that has `known` in it
where a `Maybe a` is wanted, and the other parameter it needs.
-}
places : List ( String, ( String, Mono.MonoType ), Mono.MonoExpr )
places =
    let
        none =
            ( "unused", Mono.MUnit )

        f param result =
            ( "f", functionOf param result )
    in
    [ ( "list element", none, Mono.MonoList A.zero [ value ] (Mono.mList unknown) )
    , ( "tuple", none, Mono.MonoTupleCreate A.zero (Mono.T2 value Mono.MonoUnit) (Mono.mTuple (Mono.T2 unknown Mono.MUnit)) )
    , ( "record", none, Mono.MonoRecordCreate [ ( "field", value ) ] (recordOf unknown) )
    , ( "record update"
      , ( "r", recordOf unknown )
      , Mono.MonoRecordUpdate (Mono.MonoVarLocal "r" (recordOf unknown)) [ ( "field", value ) ] (recordOf unknown)
      )
    , ( "if", none, Mono.MonoIf [ ( Mono.MonoLiteral (Mono.LBool True) Mono.MBool, value ) ] other unknown )
    , ( "else", none, Mono.MonoIf [ ( Mono.MonoLiteral (Mono.LBool True) Mono.MBool, other ) ] value unknown )
    , ( "branch", none, Mono.MonoCase "known" "known" (Mono.Leaf (Mono.Inline value)) [] unknown )
    , ( "body of a let", none, Mono.MonoLet (Mono.MonoDef "x" Mono.MonoUnit) value unknown )
    , ( "argument", f unknown unknown, call unknown unknown value unknown )
    , ( "result of a call", f unknown known, call unknown known other unknown )
    , ( "local variable", none, Mono.MonoTailCall "loop" [ ( "other", value ) ] unknown )
    , ( "record access"
      , ( "r", recordOf known )
      , Mono.MonoRecordAccess (Mono.MonoVarLocal "r" (recordOf known)) "field" unknown
      )
    , ( "path"
      , ( "r", recordOf known )
      , Mono.MonoDestruct
            (Mono.MonoDestructor "x" (Mono.MonoField "field" unknown (Mono.MonoRoot "r" (recordOf known))) unknown)
            (Mono.MonoVarLocal "x" unknown)
            unknown
      )
    ]


{-| Returns a graph of the given nodes, in which the types of `nullable` are nullable.
-}
graphOf : List Mono.MonoType -> List Mono.MonoNode -> Mono.MonoGraph
graphOf nullable nodes =
    let
        repr : Mono.ReprInfo
        repr =
            Mono.emptyReprInfo

        info : Mono.NullableInfo
        info =
            { nullCtor = "Nothing"
            , valueCtor = "Just"
            , nullWord = { nullCons = False, index = Mono.nullWordMaxIndex }
            , nullFirst = False
            }
    in
    Mono.MonoGraph
        { nodes = Array.fromList (List.map Just nodes)
        , main = Mono.StaticMain 0
        , registry = Registry.emptyRegistry
        , ctorShapes = Mono.layoutMapEmpty
        , nextLambdaIndex = 0
        , callEdges = Array.empty
        , specHasEffects = BitSet.empty
        , specValueUsed = BitSet.empty
        , ports = []
        , flagsDecoder = Nothing
        , flagsType = Nothing
        , lssMemberOrigins = Dict.empty
        , lssMemberKinds = Dict.empty
        , lssBlockedMembers = Dict.empty
        , lssMemberHashes = Dict.empty
        , nameCensus = Dict.empty
        , listCallbacks = Dict.empty
        , memberHomes = Dict.empty
        , lambdaFacts = Mono.noLambdaFacts
        , loaded = Loaded.everything
        , repr = { repr | nullable = List.foldl (\t acc -> Mono.layoutMapInsert t info acc) Mono.layoutMapEmpty nullable }
        }


{-| Returns the node of a function with the parameters `known`, `other` and `extra`.
-}
functionNode : ( String, Mono.MonoType ) -> Mono.MonoExpr -> Mono.MonoNode
functionNode extra body =
    let
        params =
            [ ( "known", known ), ( "other", unknown ), extra ]
    in
    Mono.MonoTailFunc params body (Mono.mFunction Mono.topSynth (List.map Tuple.second params) (Mono.typeOf body))


{-| Returns the node of a function that gives its one argument to the kernel function `List.name`.
-}
forwarder : String -> Mono.MonoNode
forwarder name =
    let
        list =
            Mono.mList (Mono.MVar TypeIds.firstMVarId Mono.CEcoValue)
    in
    Mono.MonoDefine
        (Mono.MonoClosure
            { lambdaId = Mono.AnonymousLambda ModuleName.list 0
            , srcLambda = Nothing
            , lssMember = Nothing
            , captures = []
            , params = [ ( "arg0", list ) ]
            , closureKind = Nothing
            , captureAbi = Nothing
            }
            (Mono.MonoCall A.zero
                (Mono.MonoVarKernel A.zero "Elm" "List" name (functionOf list list))
                [ Mono.MonoVarLocal "arg0" list ]
                list
                Mono.defaultCallInfo
            )
            (functionOf list list)
        )
        (functionOf list list)


{-| Returns the node of a definition that is the kernel function `List.name` itself.
-}
alias_ : String -> Mono.MonoNode
alias_ name =
    let
        list =
            Mono.mList (Mono.MVar TypeIds.firstMVarId Mono.CEcoValue)
    in
    Mono.MonoDefine (Mono.MonoVarKernel A.zero "Elm" "List" name (functionOf list list)) (functionOf list list)


{-| Returns the faults of a program that uses the node at the type `List known -> List known`.
-}
faultsOfUse : Mono.MonoNode -> List String
faultsOfUse node =
    let
        t =
            functionOf (Mono.mList known) (Mono.mList known)
    in
    ValidateForms.validate (graphOf [ known ] [ Mono.MonoDefine (Mono.MonoVarGlobal A.zero 1 t) t, node ])


{-| The type `Maybe (Int -> Int -> Int)`, with one stage for each argument.
-}
withFunction : Mono.MonoType
withFunction =
    maybe (functionOf Mono.MInt (functionOf Mono.MInt Mono.MInt))


suite : Test
suite =
    describe "Compiler.Monomorphize.ValidateForms"
        [ describe "a value in a place of another form is a fault" <|
            List.map
                (\( place, extra, body ) ->
                    test place <|
                        \_ ->
                            case ValidateForms.validate (graphOf [ known ] [ functionNode extra body ]) of
                                [ fault ] ->
                                    String.contains (") " ++ place ++ ": ") fault |> Expect.equal True |> Expect.onFail fault

                                faults ->
                                    Expect.fail ("not one fault: " ++ String.join "; " faults)
                )
                places
        , test "with one form for both there is none" <|
            \_ ->
                List.concatMap (\( _, extra, body ) -> ValidateForms.validate (graphOf [] [ functionNode extra body ])) places
                    |> Expect.equal []
        , test "a kernel function that only moves its values" <|
            \_ ->
                List.concatMap faultsOfUse [ alias_ "reverse", forwarder "reverse" ]
                    |> Expect.equal []
        , test "a kernel function at known types, whose values hold a function of two arguments" <|
            \_ ->
                let
                    t =
                        functionOf (Mono.mList withFunction) (Mono.mList withFunction)
                in
                ValidateForms.validate
                    (graphOf [ withFunction ]
                        [ Mono.MonoDefine (Mono.MonoVarGlobal A.zero 1 t) t
                        , Mono.MonoDefine (Mono.MonoVarKernel A.zero "Elm" "List" "reverse" t) t
                        ]
                    )
                    |> Expect.equal []
        , test "a kernel function that is not listed" <|
            \_ ->
                List.map (faultsOfUse >> List.isEmpty) [ alias_ "unheardOf", forwarder "unheardOf" ]
                    |> Expect.equal [ False, False ]
        , test "a function can use one defined after it" <|
            \_ ->
                Mono.MonoLet (Mono.MonoTailDef "first" [ ( "x", Mono.MUnit ) ] (Mono.MonoVarLocal "second" Mono.MUnit))
                    (Mono.MonoLet (Mono.MonoDef "second" Mono.MonoUnit) value known)
                    known
                    |> functionNode ( "unused", Mono.MUnit )
                    |> (\node -> ValidateForms.validate (graphOf [ known ] [ node ]))
                    |> Expect.equal []
        , test "a variable that is not bound" <|
            \_ ->
                ValidateForms.validate (graphOf [] [ functionNode ( "unused", Mono.MUnit ) (Mono.MonoVarLocal "nowhere" Mono.MUnit) ])
                    |> List.length
                    |> Expect.equal 1
        ]
