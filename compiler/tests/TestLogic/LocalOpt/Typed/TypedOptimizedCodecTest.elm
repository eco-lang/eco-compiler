module TestLogic.LocalOpt.Typed.TypedOptimizedCodecTest exposing (suite)

{-| The build writes typed-optimized graphs to disk as bytes and reads them
back (`Builder.Build` a module's local graph, `Builder.Deps.Details` a package's
global graph), so a decoder that does not read back what its encoder wrote
would give a later build something other than the graph that was saved. These
tests run the graph codecs of `Compiler.IR.Typed.Optimized` over many small
programs to check for that.

An encoded graph begins with a format-version byte, then a _string table_, the
distinct strings the rest of the encoding refers to by index (see
`Compiler.Core.StringTable`), then a _type table_, the distinct types it refers
to by id (see `Compiler.IR.Typed.TypeTable`), and then the graph itself.

The fixture is the programs that `SourceIR.Suite.StandardTestSuites` hands to
the check it is given, and those `SourceIR.MonoFailsCases.expectBeforeMonoSuite`
hands to it, which monomorphization rejects: every stage this check looks at
accepts them, and they hold what the standard catalogue cannot, such as
polymorphic recursion over a non-regular type. Each is compiled by
`TestLogic.TestPipeline.runToTypedOpt` to a typed local graph, and its global
graph is that local graph added to an empty global graph by
`Builder.GraphAssembly.addTypedLocalGraph`. A program the pipeline rejects
fails with the pipeline's message, and a graph that does not decode fails too.

For each program the test checks that:

  - re-encoding the decoded local graph gives the same bytes as encoding the
    original;
  - re-encoding the decoded global graph gives the same bytes as encoding the
    original;
  - the decoded local graph's annotations equal the original's;
  - the decoded global graph's annotations equal the original's;
  - the string table and type table at the start of the local encoding decode
    on their own.

Among what is not tested:

  - that the decoded graph equals the original apart from its annotations. The
    decoder fills some parts with fixed values, the local graph's `main` and
    `fields` among them, and a part the encoder does not write passes the
    re-encoding checks;
  - that encoding a graph is deterministic: encoding is a pure function, so
    encoding the same graph twice in one run cannot differ, and nothing here
    compares encodings made in different runs;
  - a global graph built from more than one module;
  - that an encoding with the wrong format-version byte is rejected.

-}

import Array
import Builder.GraphAssembly as GA
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.Name exposing (Name)
import Compiler.Core.StringTable as StringTable
import Compiler.IR.Canonical as Can
import Compiler.IR.Source as Src
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeTable as TypeTable
import Data.Map
import Expect exposing (Expectation)
import Maybe.Extra as Maybe
import SourceIR.MonoFailsCases as MonoFailsCases
import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| Returns the bytes of `b` as a list of numbers from 0 to 255, in order.
-}
toList : Bytes -> List Int
toList b =
    BD.decode
        (BD.loop ( Bytes.width b, [] )
            (\( n, acc ) ->
                if n <= 0 then
                    BD.succeed (BD.Done (List.reverse acc))

                else
                    BD.map (\x -> BD.Loop ( n - 1, x :: acc )) BD.unsignedInt8
            )
        )
        b
        |> Maybe.withDefault []


{-| Returns the types in the type table of `bytes`, an encoding written by
`TOpt.localGraphEncoder`, or `Nothing` if its string table or type table does
not decode. It skips the format-version byte without checking it and reads
nothing after the type table.
-}
tableTypes : Bytes -> Maybe (List (Can.Type Name))
tableTypes bytes =
    BD.decode
        (BD.unsignedInt8
            |> BD.andThen (\_ -> StringTable.tableDecoder)
            |> BD.andThen TypeTable.decoder
            |> BD.map (TypeTable.decodedTypes >> Array.toList)
        )
        bytes


{-| Compiles `srcModule` to a typed local graph and checks it, and the global
graph made from it, with the five assertions the module docstring lists.

It fails with the pipeline's message if compilation fails, and with a message
naming the local or the global graph if that graph does not decode; when
neither decodes, the message names the local graph.

-}
expectCodec : Src.Module -> Expectation
expectCodec srcModule =
    case Pipeline.runToTypedOpt srcModule of
        Err e ->
            Expect.fail e

        Ok artifacts ->
            let
                g =
                    artifacts.localGraph

                bytes =
                    BE.encode (TOpt.localGraphEncoder g)

                global =
                    GA.addTypedLocalGraph g TOpt.emptyGlobalGraph

                gbytes =
                    BE.encode (TOpt.globalGraphEncoder global)
            in
            case ( BD.decode TOpt.localGraphDecoder bytes, BD.decode TOpt.globalGraphDecoder gbytes ) of
                ( Just g2, Just global2 ) ->
                    let
                        (TOpt.LocalGraph d1) =
                            g

                        (TOpt.LocalGraph d2) =
                            g2

                        (TOpt.GlobalGraph _ _ gAnns1 _) =
                            global

                        (TOpt.GlobalGraph _ _ gAnns2 _) =
                            global2
                    in
                    Expect.all
                        [ \_ -> Expect.equal (toList bytes) (toList (BE.encode (TOpt.localGraphEncoder g2)))
                        , \_ -> Expect.equal (toList gbytes) (toList (BE.encode (TOpt.globalGraphEncoder global2)))
                        , \_ -> Expect.equal d1.annotations d2.annotations
                        , \_ -> Expect.equal (Data.Map.toList gAnns1) (Data.Map.toList gAnns2)
                        , \_ -> Expect.notEqual Nothing (tableTypes bytes)
                        ]
                        ()

                ( Nothing, _ ) ->
                    Expect.fail "local graph decode failed"

                ( _, Nothing ) ->
                    Expect.fail "global graph decode failed"


{-| The codec round-trip tests: `expectCodec` applied to the programs of
`SourceIR.Suite.StandardTestSuites.expectSuite` and of
`SourceIR.MonoFailsCases.expectBeforeMonoSuite`.
-}
suite : Test
suite =
    Test.describe "TypedOptimized .ecot v2 codec (cache-serialization S3, G5)"
        [ StandardTestSuites.expectSuite expectCodec "round-trips through the v2 codec"
        , MonoFailsCases.expectBeforeMonoSuite expectCodec "round-trips through the v2 codec"
        ]
