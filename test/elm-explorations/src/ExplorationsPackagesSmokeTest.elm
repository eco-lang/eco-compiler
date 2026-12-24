module ExplorationsPackagesSmokeTest exposing (main)

{-| The elm-explorations packages download, compile and link on every runner.

The program imports one pure value from four of the packages (markdown, webgl,
benchmark, test) and logs each, without reaching any kernel of theirs; the
project's elm.json also lists linear-algebra, so it is compiled too. Its `main`
is a worker that logs and stops.

-}

-- CHECK: markdown: { defaultHighlighting = Nothing, githubFlavored = Just { breaks = False, tables = False }, sanitize = True, smartypants = False }
-- CHECK: depth test: DepthTest 513 True 0 1
-- CHECK: benchmark buckets: 25
-- CHECK: test failure: Nothing

import Benchmark.Status
import Expect
import Markdown
import Test.Runner
import WebGL.Settings.DepthTest


main : Program () () ()
main =
    Platform.worker
        { init = \_ -> ( report, Cmd.none )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }


{-| Logs one value from each of the four imported packages.
-}
report : ()
report =
    let
        _ =
            Debug.log "markdown" Markdown.defaultOptions

        _ =
            Debug.log "depth test" WebGL.Settings.DepthTest.default

        _ =
            Debug.log "benchmark buckets" Benchmark.Status.numBuckets

        _ =
            Debug.log "test failure" (Test.Runner.getFailureReason (Expect.equal 1 1))
    in
    ()
