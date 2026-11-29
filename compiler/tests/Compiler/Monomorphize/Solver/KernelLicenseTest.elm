module Compiler.Monomorphize.Solver.KernelLicenseTest exposing (suite)

{-| Tests for the kernel license table in `Compiler.Monomorphize.Solver.KernelSetFacts`,
where a wrong entry can miscompile a program. They check that a licensed call to
`List.cons` can leave a function-typed position with a single known function,
that the table refuses the kernels it must refuse, and that `licenseApplies` refuses an occurrence whose type the license
does not fit.

The solver's lambda-set specialization (LSS) records, for each function-typed
position, the set of functions that can reach it, its _members_. A position
whose set has exactly one member can be called directly. In the monomorphized
graph each function type carries an annotation for its set: among other forms,
an `LSet` lists known members and an `LTop` stands for unknown ones. A kernel is
a runtime function written outside Elm, so the solver cannot see how function
values pass through one. A _license_ is a `TypeFaithful` row in
`KernelSetFacts`: the claim that function values pass through the kernel only
along the type variables its Elm type shares, so that members may be carried
across the call. The rules for rows and their scopes are stated in
`KernelSetFacts`. What matters here is that a missing license costs precision,
while a wrong one can produce a one-member set naming the wrong function, and so
a direct call to it.

Tests 1 and 2 compile a small program each (`partialKernelModule`,
`consFunctionModule`) with `run`, and read the lambda-set annotations on the
types the result's registry records for the specializations of globals named
`cons`. Both programs pass the global `inc : Int -> Int` to `List.cons`, which
the test pipeline defines as an alias of the `List.cons` kernel. The other
tests read the table directly, or call `licenseApplies` on canonical types
built in this module. Except in test 11, which uses `Json.addEntry`'s own
license, the licenses are made here, and the scalar test is `noScalars` unless
a test says otherwise.

What the tests establish:

  - Test 1: with `consInc = List.cons inc` applying `List.cons` to one
    argument, some specialization type recorded for `cons` has, on the arrow
    of its first parameter (the `Int -> Int` element), an `LSet` whose one
    member is one the graph records as standing for the global `inc`.
  - Test 2: the same, for `List.cons inc []`.
  - Test 3: no kernel in `neverLicensable` has a row.
  - Test 4: `factFor` gives `Nothing` for a prefix, home and name that no kernel has.
  - Test 9: an `Inert` license is accepted for `String -> Int` and for
    `String -> Task Never ()`, and refused when an argument or the final result
    is or contains a type variable (`String -> a`, `String -> Task x ()`) or an
    arrow (`(Int -> Int) -> Int`, `String -> List (Int -> Int)`).
  - Test 9b: with `comparable` and `number` treated as scalars, an `Inert`
    license is accepted for `comparable -> comparable -> Order` and
    `number -> number`, and refused for `a -> a` and `List a -> Int`.
  - Test 9c: an `Inert` license is accepted for an alias `Task Never String`
    whose `Holey` body is `Task x a`, refused when an alias argument is an
    arrow or a type variable, and refused for an alias whose body is an arrow.
  - Test 10: a `TransportsAs` license with the shape `Array a -> List a`
    accepts `Array String -> List String` and
    `Array (Int -> Int) -> List (Int -> Int)`, and refuses different element
    types on the two sides, the constructors swapped, `Set` for `Array`, and
    `String`.
  - Test 11: `Json.addEntry` has a `TypeFaithful` row, and its license accepts
    `(String -> Value) -> String -> Value -> Value` and the same with
    `Int -> Int` for `String`, and refuses a different type for the encoder's
    argument and the element, an `Int` accumulator, and a first parameter that
    is not an arrow.
  - Test 12: every `TransportsAs` shape is a function shape.
  - Test 13: every `TransportsAs` shape equals the shape of the kernel's
    annotation in `Compiler.Type.KernelIntrinsics`, under each of the `Elm`
    and `Eco` prefixes that has one; an annotation `shapeOfAnnotation` cannot
    express fails the test. At least one row has an annotation to compare
    with.
  - Test 14: a `TransportsAs` license with the shape `a -> a` accepts `p -> p`
    and refuses `p -> q`.
  - Test 15: the kernel prefix is part of the key (SD-16,
    plans/kernel-table-prefix-keys.md). `File.size` has a row for elm/file and
    none under the `Eco` prefix, and `MVar.new` a row for eco/kernel and none
    under the `Elm` prefix. (eco/kernel's own `File.size`, which shared the home
    with elm/file, was removed: plans/compiler-io-on-eco-system.md.)

The audit records and file pins kept beside the table
(`kernel-license-audit.csv`, `kernel-license-files.csv`) are checked by
`test/scripts/check-kernel-license-manifest.sh`, since Elm tests cannot read
files: tests 5 to 8 and 16 moved there. It checks that every license pins at least one C++ file, only from its own
kernel's tree; that every row has an audit carrying the required markers; and
that a license is `Inert` exactly when its audit class is `vacuous`.

Among what is not tested: the transport of a kernel with no
license, since the test pipeline builds alias nodes only for `List.cons` and
`List.map2`, and both are licensed; a `Transports` license, which
`licenseApplies` accepts at any occurrence; whether any row's audit is true;
and a `TransportsAs` row whose kernel has no intrinsic annotation, which test
13 skips.

-}

import Array
import Compiler.AST.SourceBuilder
    exposing
        ( binopsExpr
        , callExpr
        , intExpr
        , listExpr
        , makeModuleWithTypedDefs
        , pVar
        , qualVarExpr
        , tLambda
        , tType
        , varExpr
        )
import Compiler.Config as Config
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.IR.Source as Src
import Compiler.Monomorphize.Solver.KernelSetFacts as KernelSetFacts exposing (TypeShape(..))
import Compiler.Type.KernelIntrinsics as KernelIntrinsics
import Dict
import Expect
import Hash
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The kernel license tests, as the module docstring lists them.
-}
suite : Test
suite =
    Test.describe "LSS_022 kernel parametricity license"
        [ Test.test "1. transport pin: a PARTIALLY applied licensed kernel still transports (no arity rule)" <|
            \() ->
                -- A license has no per-parameter positions to align with the
                -- call's arity, so it applies to this partial application too.
                case run partialKernelModule of
                    Err msg ->
                        Expect.fail msg

                    Ok graph ->
                        let
                            annos =
                                allAnnos "cons" graph
                        in
                        if List.isEmpty annos then
                            Expect.fail "no List.cons demand reached the registry — the fixture is not exercising the kernel boundary"

                        else if elementCarriesIncOnly graph then
                            Expect.pass

                        else
                            Expect.fail
                                ("expected `inc`'s member, alone, on the element arrow of a List.cons demand, got: "
                                    ++ describeAnnos (elementAnnos graph)
                                    ++ " (inc's members: "
                                    ++ String.join "," (List.map String.fromInt (incMembers graph))
                                    ++ ")"
                                )
        , Test.test "2. transport pin: the licensed cheap-class `List.cons` transports its element too" <|
            \() ->
                case run consFunctionModule of
                    Err msg ->
                        Expect.fail msg

                    Ok graph ->
                        let
                            annos =
                                allAnnos "cons" graph
                        in
                        if List.isEmpty annos then
                            Expect.fail "no List.cons demand reached the registry — the fixture is not exercising the kernel boundary"

                        else if elementCarriesIncOnly graph then
                            Expect.pass

                        else
                            Expect.fail
                                ("expected `inc`'s member, alone, on the element arrow of a List.cons demand, got: "
                                    ++ describeAnnos (elementAnnos graph)
                                    ++ " (inc's members: "
                                    ++ String.join "," (List.map String.fromInt (incMembers graph))
                                    ++ ")"
                                )
        , Test.test "3. containment: the REJECTED classes are not licensed" <|
            \() ->
                let
                    licensed =
                        List.filter (\( prefix, home, name ) -> KernelSetFacts.factFor prefix home name /= Nothing)
                            neverLicensable
                in
                if List.isEmpty licensed then
                    Expect.pass

                else
                    Expect.fail
                        ("these kernels are on the never-license list but carry a row: "
                            ++ String.join ", " (List.map keyName licensed)
                        )
        , Test.test "4. containment: an unaudited kernel has no row (LSS_004 full poison is the default)" <|
            \() ->
                Expect.equal Nothing (KernelSetFacts.factFor "Elm" "NoSuchHome" "noSuchKernel")
        , Test.test "9. verification: an Inert license is REFUSED at a function-capable occurrence" <|
            \() ->
                -- An `Inert` row claims that the kernel's type has no position
                -- able to hold a function. `licenseApplies` checks that claim
                -- again against each occurrence's type.
                Expect.all
                    [ \() -> Expect.equal True (KernelSetFacts.licenseApplies noScalars inertLicense (cFun cString cInt))
                    , \() -> Expect.equal True (KernelSetFacts.licenseApplies noScalars inertLicense (cFun cString (cCon "Task" [ cCon "Never" [], cUnit ])))

                    -- A type variable, bare or as a type argument, is refused.
                    , \() -> Expect.equal False (KernelSetFacts.licenseApplies noScalars inertLicense (cFun cString (cVar "a")))
                    , \() -> Expect.equal False (KernelSetFacts.licenseApplies noScalars inertLicense (cFun cString (cCon "Task" [ cVar "x", cUnit ])))

                    -- So is an arrow off the top-level spine.
                    , \() -> Expect.equal False (KernelSetFacts.licenseApplies noScalars inertLicense (cFun (cFun cInt cInt) cInt))
                    , \() -> Expect.equal False (KernelSetFacts.licenseApplies noScalars inertLicense (cFun cString (cCon "List" [ cFun cInt cInt ])))
                    ]
                    ()
        , Test.test "9b. verification: a SCALAR-constrained variable is not function-capable (ruling R1)" <|
            \() ->
                -- `comparable` and `number` range only over types that cannot
                -- hold a function.
                let
                    scalars name =
                        name == "comparable" || name == "number"
                in
                Expect.all
                    [ \() -> Expect.equal True (KernelSetFacts.licenseApplies scalars inertLicense (cFun (cVar "comparable") (cFun (cVar "comparable") (cCon "Order" []))))
                    , \() -> Expect.equal True (KernelSetFacts.licenseApplies scalars inertLicense (cFun (cVar "number") (cVar "number")))

                    -- An ordinary variable stays function-capable.
                    , \() -> Expect.equal False (KernelSetFacts.licenseApplies scalars inertLicense (cFun (cVar "a") (cVar "a")))

                    -- So does one reached through a container.
                    , \() -> Expect.equal False (KernelSetFacts.licenseApplies scalars inertLicense (cFun (cCon "List" [ cVar "a" ]) cInt))
                    ]
                    ()
        , Test.test "9c. verification: a parameterised ALIAS is judged by its ARGS, not by its Holey body" <|
            \() ->
                -- In the `Holey` body `Task x a`, `x` and `a` are the alias's
                -- parameters, standing for its arguments, not free variables.
                let
                    taskAlias err ok =
                        Can.TAlias testHome
                            "Task"
                            [ ( "x", err ), ( "a", ok ) ]
                            (Can.Holey (cCon "Task" [ cVar "x", cVar "a" ]))
                in
                Expect.all
                    [ \() -> Expect.equal True (KernelSetFacts.licenseApplies noScalars inertLicense (taskAlias (cCon "Never" []) cString))

                    -- An argument that can hold a function is refused.
                    , \() -> Expect.equal False (KernelSetFacts.licenseApplies noScalars inertLicense (taskAlias (cCon "Never" []) (cFun cInt cInt)))
                    , \() -> Expect.equal False (KernelSetFacts.licenseApplies noScalars inertLicense (taskAlias (cVar "e") cString))

                    -- So is an arrow in the alias's body.
                    , \() ->
                        Expect.equal False
                            (KernelSetFacts.licenseApplies noScalars
                                inertLicense
                                (Can.TAlias testHome "Handler" [ ( "a", cString ) ] (Can.Holey (cFun (cVar "a") cInt)))
                            )
                    ]
                    ()
        , Test.test "10. verification: a declared shape matches only its instances" <|
            \() ->
                let
                    tunnel =
                        shapeLicense (KernelSetFacts.TsFun (KernelSetFacts.TsCon "Array" [ KernelSetFacts.TsVar "a" ]) (KernelSetFacts.TsCon "List" [ KernelSetFacts.TsVar "a" ]))
                in
                Expect.all
                    [ -- An instance of the shape matches.
                      \() -> Expect.equal True (KernelSetFacts.licenseApplies noScalars tunnel (cFun (cCon "Array" [ cString ]) (cCon "List" [ cString ])))

                    -- So does an instance whose element is a function.
                    , \() -> Expect.equal True (KernelSetFacts.licenseApplies noScalars tunnel (cFun (cCon "Array" [ cFun cInt cInt ]) (cCon "List" [ cFun cInt cInt ])))

                    -- `a` must be the same type on both sides: the shared
                    -- variable is the path the license claims a value takes.
                    , \() -> Expect.equal False (KernelSetFacts.licenseApplies noScalars tunnel (cFun (cCon "Array" [ cString ]) (cCon "List" [ cInt ])))

                    -- Swapped constructors, a wrong constructor and a non-function type do not match.
                    , \() -> Expect.equal False (KernelSetFacts.licenseApplies noScalars tunnel (cFun (cCon "List" [ cString ]) (cCon "Array" [ cString ])))
                    , \() -> Expect.equal False (KernelSetFacts.licenseApplies noScalars tunnel (cFun (cCon "Set" [ cString ]) (cCon "List" [ cString ])))
                    , \() -> Expect.equal False (KernelSetFacts.licenseApplies noScalars tunnel cString)
                    ]
                    ()
        , Test.test "11. verification: Json.addEntry's shipped shape accepts its real use and rejects drift" <|
            \() ->
                case KernelSetFacts.factFor "Elm" "Json" "addEntry" of
                    Just (KernelSetFacts.TypeFaithful license) ->
                        let
                            value =
                                cCon "Value" []
                        in
                        Expect.all
                            [ -- The row's shape is `(a -> Value) -> a -> Value -> Value`;
                              -- here `a` is `String`.
                              \() -> Expect.equal True (KernelSetFacts.licenseApplies noScalars license (cFun (cFun cString value) (cFun cString (cFun value value))))

                            -- Here `a` is a function type.
                            , \() -> Expect.equal True (KernelSetFacts.licenseApplies noScalars license (cFun (cFun (cFun cInt cInt) value) (cFun (cFun cInt cInt) (cFun value value))))

                            -- Refused: the encoder's argument and the element differ.
                            , \() -> Expect.equal False (KernelSetFacts.licenseApplies noScalars license (cFun (cFun cString value) (cFun cInt (cFun value value))))

                            -- Refused: the accumulator is not a `Value`.
                            , \() -> Expect.equal False (KernelSetFacts.licenseApplies noScalars license (cFun (cFun cString value) (cFun cString (cFun cInt cInt))))

                            -- Refused: the first parameter is not an arrow.
                            , \() -> Expect.equal False (KernelSetFacts.licenseApplies noScalars license (cFun cString (cFun cString (cFun value value))))
                            ]
                            ()

                    _ ->
                        Expect.fail "Json.addEntry should carry a TypeFaithful row with a declared shape"
        , Test.test "12. discipline: every TransportsAs row's shape is a function type" <|
            \() ->
                let
                    bad =
                        List.filterMap
                            (\( key, fact ) ->
                                case fact of
                                    KernelSetFacts.TypeFaithful license ->
                                        case license.scope of
                                            KernelSetFacts.TransportsAs (KernelSetFacts.TsFun _ _) ->
                                                Nothing

                                            KernelSetFacts.TransportsAs _ ->
                                                Just (keyName key)

                                            _ ->
                                                Nothing

                                    KernelSetFacts.Positional _ ->
                                        Nothing
                            )
                            KernelSetFacts.rows
                in
                Expect.equal [] bad
        , Test.test "13. sync: every declared shape EQUALS the kernel's intrinsic annotation" <|
            \() ->
                -- The two tables are written separately, and a shape that
                -- differs from the annotation can stop the license applying at
                -- the kernel's occurrences.
                let
                    mismatched =
                        List.filterMap
                            (\( ( prefix, home, name ), fact ) ->
                                case fact of
                                    KernelSetFacts.TypeFaithful license ->
                                        case license.scope of
                                            KernelSetFacts.TransportsAs shape ->
                                                -- The kernel's annotation, under the row's own
                                                -- prefix, must have a shape, and that shape must be
                                                -- the declared one. A kernel with no annotation is
                                                -- skipped.
                                                if List.all (\annotationShape -> annotationShape == Just shape) (intrinsicShapesFor prefix home name) then
                                                    Nothing

                                                else
                                                    Just (keyName ( prefix, home, name ))

                                            _ ->
                                                Nothing

                                    KernelSetFacts.Positional _ ->
                                        Nothing
                            )
                            KernelSetFacts.rows

                    -- Rows that have an annotation to compare with, so the
                    -- check is not passing because it skipped everything.
                    compared =
                        List.filter
                            (\( ( prefix, home, name ), fact ) ->
                                case fact of
                                    KernelSetFacts.TypeFaithful { scope } ->
                                        case scope of
                                            KernelSetFacts.TransportsAs _ ->
                                                not (List.isEmpty (intrinsicShapesFor prefix home name))

                                            _ ->
                                                False

                                    KernelSetFacts.Positional _ ->
                                        False
                            )
                            KernelSetFacts.rows
                in
                Expect.equal ( [], True ) ( mismatched, not (List.isEmpty compared) )
        , Test.test "14. a TsVar claim is load-bearing: two DIFFERENT variables do not satisfy it" <|
            \() ->
                -- Two type variables are the same type only when they are the
                -- same variable.
                let
                    tunnel =
                        shapeLicense (KernelSetFacts.TsFun (KernelSetFacts.TsVar "a") (KernelSetFacts.TsVar "a"))
                in
                Expect.all
                    [ \() -> Expect.equal True (KernelSetFacts.licenseApplies noScalars tunnel (cFun (cVar "p") (cVar "p")))
                    , \() -> Expect.equal False (KernelSetFacts.licenseApplies noScalars tunnel (cFun (cVar "p") (cVar "q")))
                    ]
                    ()
        , Test.test "15. the kernel prefix is part of the key (SD-16): a row is found only under its own prefix" <|
            \() ->
                -- elm/file has a kernel `File.size` and eco/kernel a kernel `MVar.new`; neither
                -- row is found under the other prefix.
                Expect.equal
                    ( ( isLicensed "Elm" "File" "size", KernelSetFacts.factFor "Eco" "File" "size" )
                    , ( isLicensed "Eco" "MVar" "new", KernelSetFacts.factFor "Elm" "MVar" "new" )
                    )
                    ( ( True, Nothing ), ( True, Nothing ) )
        ]


{-| Tells whether the kernel has a `TypeFaithful` row.
-}
isLicensed : String -> String -> String -> Bool
isLicensed prefix home name =
    case KernelSetFacts.factFor prefix home name of
        Just (KernelSetFacts.TypeFaithful _) ->
            True

        _ ->
            False


{-| Returns the shape of the annotation that `Compiler.Type.KernelIntrinsics`
has for the kernel `prefix.Kernel.home.name`, as a list of one, or `Nothing`
in it when the annotation has a form `shapeOfAnnotation` cannot express. The
list is empty when the kernel has no annotation.
-}
intrinsicShapesFor : String -> String -> String -> List (Maybe KernelSetFacts.TypeShape)
intrinsicShapesFor prefix home name =
    KernelIntrinsics.lookup prefix home name
        |> Maybe.map List.singleton
        |> Maybe.withDefault []
        |> List.map (\row -> shapeOfAnnotation (annotationType row.annotation))


{-| Returns the `TypeShape` of an annotation, or `Nothing` when it contains a
record, a tuple or an alias, which a shape cannot express, so that a
`TransportsAs` row's shape can be compared with the kernel's annotation in
`Compiler.Type.KernelIntrinsics`.
-}
shapeOfAnnotation : Can.Type String -> Maybe TypeShape
shapeOfAnnotation tipe =
    case tipe of
        Can.TVar name ->
            Just (TsVar name)

        Can.TLambda _ arg result ->
            Maybe.map2 TsFun (shapeOfAnnotation arg) (shapeOfAnnotation result)

        Can.TType _ name args ->
            Maybe.map (TsCon name) (traverseShapes args)

        Can.TUnit ->
            Just (TsCon "()" [])

        _ ->
            Nothing


{-| Returns the shapes of `types` in order, or `Nothing` if any of them has
none.
-}
traverseShapes : List (Can.Type String) -> Maybe (List TypeShape)
traverseShapes types =
    case types of
        [] ->
            Just []

        t :: rest ->
            Maybe.map2 (::) (shapeOfAnnotation t) (traverseShapes rest)


{-| Returns the type inside an annotation, without its set of quantified
variables.
-}
annotationType : Can.Annotation String -> Can.Type String
annotationType (Can.Forall _ tipe) =
    tipe



-- ====== Can.Type FIXTURES (for the pure verification tests) ======


{-| The module, `Test` in the package `elm/core`, given as the home of every
type `cCon` builds and of the aliases in test 9c. `licenseApplies` compares
type constructors by name alone, so the home does not affect any result.
-}
testHome : ModuleName.Canonical
testHome =
    ModuleName.Canonical ( "elm", "core" ) "Test"


{-| Builds the type variable with the given name.
-}
cVar : String -> Can.Type String
cVar =
    Can.TVar


{-| Builds a type constructor, homed in `testHome`, applied to the given
arguments.
-}
cCon : String -> List (Can.Type String) -> Can.Type String
cCon =
    Can.TType testHome


{-| Builds the function type from an argument type to a result type.
-}
cFun : Can.Type String -> Can.Type String -> Can.Type String
cFun =
    Can.tLambda


{-| The unit type.
-}
cUnit : Can.Type String
cUnit =
    Can.TUnit


{-| The type `Int`, homed in `testHome`.
-}
cInt : Can.Type String
cInt =
    cCon "Int" []


{-| The type `String`, homed in `testHome`.
-}
cString : Can.Type String
cString =
    cCon "String" []


{-| Answers `False` for every type variable, so that `licenseApplies` treats
every variable as able to hold a function. The solver's own calls pass
`Compiler.Monomorphize.Solver.Engine.isScalarVar` instead, which answers `True` for a
`number` or `comparable` variable.
-}
noScalars : String -> Bool
noScalars _ =
    False


{-| An `Inert` license.
-}
inertLicense : KernelSetFacts.License
inertLicense =
    { scope = KernelSetFacts.Inert }


{-| Builds a `TransportsAs` license for `shape`.
-}
shapeLicense : KernelSetFacts.TypeShape -> KernelSetFacts.License
shapeLicense shape =
    { scope = KernelSetFacts.TransportsAs shape }



-- ====== THE NEVER-LICENSE LIST ======


{-| Kernels, as home and name, that must have no row in `KernelSetFacts`. Test
3 fails if any of them has one. The comment above each group gives the reason
that group is refused.
-}
neverLicensable : List ( String, String, String )
neverLicensable =
    [ -- `Scheduler.binding` builds a runtime closure that lands where no type
      -- variable names it; it has not been audited. `Platform.sendToApp` and
      -- `sendToSelf` push a message into a process mailbox, and a different
      -- call receives it.
      ( "Elm", "Scheduler", "binding" )
    , ( "Elm", "Platform", "sendToApp" )
    , ( "Elm", "Platform", "sendToSelf" )

    -- Each stores a tagger or callback that is applied at a later, unconnected
    -- call.
    , ( "Elm", "Platform", "map" )
    , ( "Elm", "Time", "setInterval" )

    -- The kernel's implementation takes a function argument that its Elm type,
    -- `Task x Posix`, does not mention.
    , ( "Elm", "Time", "now" )

    -- A value one call puts into an MVar is handed back by a different call,
    -- with no type variable joining the two.
    , ( "Eco", "MVar", "put" )
    , ( "Eco", "MVar", "read" )
    , ( "Eco", "MVar", "take" )

    -- The boundary with the embedding host. VirtualDom keeps its nodes, and
    -- the taggers `map` is given, in runtime storage.
    , ( "Elm", "Browser", "application" )
    , ( "Elm", "Browser", "element" )
    , ( "Elm", "VirtualDom", "node" )
    , ( "Elm", "VirtualDom", "on" )
    , ( "Elm", "VirtualDom", "map" )
    , ( "Elm", "VirtualDom", "lazy" )

    -- Retypes an arbitrary value as the opaque `Value`.
    , ( "Elm", "Json", "wrap" )

    -- `a -> b` with the two variables unshared, so no flow can be stated.
    , ( "Elm", "Debugger", "unsafeCoerce" )

    -- The compiler supplies a type descriptor and lowers these specially.
    , ( "Elm", "Debug", "toString" )
    , ( "Elm", "Debug", "log" )
    ]



-- ====== HARNESS ======


{-| Monomorphizes `srcModule` through the test pipeline with the solver engine,
the default specialization limits and the default LSS configuration, without
global optimization. The update `enabled = True` changes nothing, since
`Config.defaultLss` already has it.
-}
run : Src.Module -> Result String Mono.MonoGraph
run srcModule =
    let
        defaults =
            Config.defaultLss
    in
    -- NoPreMono (plans/staging-honesty-and-production-test-pipeline.md P1.4): this pins an LSS
    -- analysis rule on a hand-written shape that pre-mono alias forwarding / eta-expansion
    -- rewrite before the solver sees it.
    Pipeline.runSolverMonoWithLimitsNoPreMono
        Config.defaultLimits
        { defaults | enabled = True }
        srcModule


{-| Renders a row's key as `Home.name`, for failure messages.
-}
keyName : ( String, String, String ) -> String
keyName ( prefix, home, name ) =
    prefix ++ ".Kernel." ++ home ++ "." ++ name


{-| Returns the type of every specialization the graph's registry records for a
global named `target`, in any module, as its reverse mapping holds it.
-}
demandsOf : String -> Mono.MonoGraph -> List Mono.MonoType
demandsOf target (Mono.MonoGraph g) =
    Array.foldl
        (\entry acc ->
            case entry of
                Just ( Mono.Global _ name, monoType ) ->
                    if name == target then
                        monoType :: acc

                    else
                        acc

                _ ->
                    acc
        )
        []
        g.registry.reverseMapping


{-| Returns the lambda-set annotation of every function type within `t`,
looking inside function arguments and results, list elements, tuple elements,
record fields and custom-type arguments. Any other type contributes none.
-}
annosOf : Mono.MonoType -> List Mono.LambdaSetAnno
annosOf t =
    case t of
        Mono.MFunction _ anno args ret ->
            anno :: (List.concatMap (\arg -> annosOf (Hash.value arg)) args ++ annosOf (Hash.value ret))

        Mono.MList _ el ->
            annosOf (Hash.value el)

        Mono.MTuple _ els ->
            List.concatMap (\el -> annosOf (Hash.value el)) (Mono.tupleToList els)

        Mono.MRecord _ fields ->
            Dict.foldl (\_ ft acc -> acc ++ annosOf (Hash.value ft)) [] fields

        Mono.MCustom _ _ _ args ->
            List.concatMap (\arg -> annosOf (Hash.value arg)) args

        _ ->
            []


{-| Returns every lambda-set annotation within the specialization types the
graph's registry records for globals named `target`.
-}
allAnnos : String -> Mono.MonoGraph -> List Mono.LambdaSetAnno
allAnnos target graph =
    List.concatMap annosOf (demandsOf target graph)


{-| Returns the members the graph records as standing for the global `inc`
(`OriginGlobal` of a global named `inc`).
-}
incMembers : Mono.MonoGraph -> List Int
incMembers (Mono.MonoGraph g) =
    Dict.foldl
        (\member origin acc ->
            case origin of
                Mono.OriginGlobal _ "inc" ->
                    member :: acc

                _ ->
                    acc
        )
        []
        g.lssMemberOrigins


{-| Returns the annotation on the element arrow of each specialization type the
registry records for `cons`: the arrow of its first parameter's type, the
`Int -> Int` element. A demand whose first parameter is not a function gives
none.
-}
elementAnnos : Mono.MonoGraph -> List Mono.LambdaSetAnno
elementAnnos graph =
    List.filterMap
        (\demand ->
            case demand of
                Mono.MFunction _ _ (first :: _) _ ->
                    case Hash.value first of
                        Mono.MFunction _ anno _ _ ->
                            Just anno

                        _ ->
                            Nothing

                _ ->
                    Nothing
        )
        (demandsOf "cons" graph)


{-| Tells whether some `cons` demand's element arrow is annotated with a
one-member `LSet` whose member stands for `inc`.
-}
elementCarriesIncOnly : Mono.MonoGraph -> Bool
elementCarriesIncOnly graph =
    let
        members =
            incMembers graph
    in
    List.any
        (\anno ->
            case anno of
                Mono.LSet [ m ] ->
                    List.member m members

                _ ->
                    False
        )
        (elementAnnos graph)


{-| Renders annotations as a comma-separated list, such as `LTop, LSet[3,7]`, for
failure messages.
-}
describeAnnos : List Mono.LambdaSetAnno -> String
describeAnnos annos =
    String.join ", "
        (List.map
            (\anno ->
                case anno of
                    Mono.LTop _ ->
                        "LTop"

                    Mono.LVar n ->
                        "LVar" ++ String.fromInt n

                    Mono.LSet ms ->
                        "LSet[" ++ String.join "," (List.map String.fromInt ms) ++ "]"

                    Mono.LPartial ms ->
                        "LPartial[" ++ String.join "," (List.map String.fromInt ms) ++ "]"
            )
            annos
        )



-- ====== FIXTURES ======


{-| The source type `Int`.
-}
tInt : Src.Type
tInt =
    tType "Int" []


{-| The source type `Int -> Int`, the type of `inc` in both programs.
-}
hInt : Src.Type
hInt =
    tLambda tInt tInt


{-| Builds the source type `List el`.
-}
tListOf : Src.Type -> Src.Type
tListOf el =
    tType "List" [ el ]


{-| The program for test 1. `inc` adds one to an `Int`, `consInc` is
`List.cons inc`, which applies `List.cons` to one of its two arguments, and
`testValue` is `consInc []`.

`inc` is the call's argument itself, not an element of a list literal.
`Compiler.Monomorphize.Solver.Translate.injectArgLambdaMember`, which gives a call's
parameter the member of the function passed to it, adds a global's member when
the argument expression is that global, and adds nothing for a list literal.

-}
partialKernelModule : Src.Module
partialKernelModule =
    makeModuleWithTypedDefs "Test"
        [ { name = "inc"
          , args = [ pVar "x" ]
          , tipe = hInt
          , body = binopsExpr [ ( varExpr "x", "+" ) ] (intExpr 1)
          }
        , { name = "consInc"
          , args = []
          , tipe = tLambda (tListOf hInt) (tListOf hInt)
          , body = callExpr (qualVarExpr "List" "cons") [ varExpr "inc" ]
          }
        , { name = "testValue"
          , args = []
          , tipe = tListOf hInt
          , body = callExpr (varExpr "consInc") [ listExpr [] ]
          }
        ]


{-| The program for test 2. `inc` adds one to an `Int`, and `testValue` is
`List.cons inc []`, which applies `List.cons` to both of its arguments with
`Int -> Int` as the element type.
-}
consFunctionModule : Src.Module
consFunctionModule =
    makeModuleWithTypedDefs "Test"
        [ { name = "inc"
          , args = [ pVar "x" ]
          , tipe = hInt
          , body = binopsExpr [ ( varExpr "x", "+" ) ] (intExpr 1)
          }
        , { name = "testValue"
          , args = []
          , tipe = tListOf hInt
          , body =
                callExpr (qualVarExpr "List" "cons")
                    [ varExpr "inc"
                    , listExpr []
                    ]
          }
        ]
