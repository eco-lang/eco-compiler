port module ElmBench exposing (main)

{-| Runs benchmark workloads as compiled by the official Elm compiler. That compiler cannot build
`Bench`, the program that runs them for eco, because `Bench` uses eco/system.

A workload is a function that does its work at a given size and returns whether its check passed.
This program is a worker without a user interface: a request names a workload and a size, and the
answer is the result of that one run. It does no timing.

The names used here name the same workloads in `Bench`, which also has workloads that are not here.

Build it from this file's directory with

    elm make ElmBench.elm --optimize --output=../build/elm-bench.js

-}

import Adler32
import ArrayBuild
import ArrayCallbacks
import ArrayRead
import Base64
import BinaryFormat
import BinaryTrees
import Brainfuck
import BytesCodec
import BytesFrame
import BytesRows
import Crc32
import CsvParser
import CsvSplit
import DecodedSnapshot
import DictAlgebra
import DictKeys
import DictOps
import Dijkstra
import DirectCallKernels
import ExprParser
import FannkuchRedux
import Fasta
import Fib
import FloatSum
import FloodFill
import FloydWarshall
import CtorLoops
import HotLambda
import JsonCoords
import JsonDecoders
import JsonDict
import JsonEncode
import JsonParser
import JsonPhases
import JsonShapes
import KNucleotide
import KernelCallbacks
import Levenshtein
import Lexer
import Life
import ListFilter
import ListFold
import ListMap
import ListOrigin
import Lru
import Mandelbrot
import MatMul
import MerkleTrees
import NBody
import NQueens
import NSieve
import NSieveBits
import PairKeys
import Platform
import Popcount
import Prng
import RevComp
import SExpr
import SetAlgebra
import SetDistinct
import Sha256
import ShuffleSort
import Sort
import SpectralNorm
import StringBuild
import StringCallbacks
import StringCompare
import StringInPlace
import StringSearch
import Sudoku
import TypeKeys
import UnicodeString
import Utf8Bytes
import WordFreq


{-| Creates a subscription to the requests to run a workload.
-}
port toBench : ({ name : String, size : Int } -> msg) -> Sub msg


{-| Sends the answer to a request: whether the check of the workload passed, or `Nothing`, which
arrives as `null`, for an unknown name.
-}
port fromBench : Maybe Bool -> Cmd msg


{-| Returns the workload called `name`, if there is one.
-}
bench : String -> Maybe (Int -> Bool)
bench name =
    case name of
        "fib" ->
            Just Fib.bench

        "binary-trees" ->
            Just BinaryTrees.bench

        "list-map" ->
            Just ListMap.bench

        "list-filter" ->
            Just ListFilter.bench

        "list-fold" ->
            Just ListFold.bench

        "dict" ->
            Just DictOps.bench

        "mandelbrot" ->
            Just Mandelbrot.bench

        "sort" ->
            Just Sort.bench

        "float-sum" ->
            Just FloatSum.bench

        "nbody" ->
            Just NBody.bench

        "spectral-norm" ->
            Just SpectralNorm.bench

        "fannkuch-redux" ->
            Just FannkuchRedux.bench

        "nsieve" ->
            Just NSieve.bench

        "merkletrees" ->
            Just MerkleTrees.bench

        "lru" ->
            Just Lru.bench

        "fasta" ->
            Just Fasta.bench

        "nqueens" ->
            Just NQueens.bench

        "k-nucleotide" ->
            Just KNucleotide.bench

        "life" ->
            Just Life.bench

        "brainfuck" ->
            Just Brainfuck.bench

        "revcomp" ->
            Just RevComp.bench

        "sha256" ->
            Just Sha256.bench

        "bytes-static" ->
            Just BytesCodec.benchStatic

        "bytes-dynamic" ->
            Just BytesCodec.benchDynamic

        "json" ->
            Just JsonCoords.bench

        "expr-parser" ->
            Just ExprParser.bench

        "dijkstra" ->
            Just Dijkstra.bench

        "word-freq" ->
            Just WordFreq.bench

        "sudoku" ->
            Just Sudoku.bench

        "flood-fill" ->
            Just FloodFill.bench

        "matmul" ->
            Just MatMul.bench

        "floyd-warshall" ->
            Just FloydWarshall.bench

        "levenshtein" ->
            Just Levenshtein.bench

        "unicode-string" ->
            Just UnicodeString.bench

        "nsieve-bits" ->
            Just NSieveBits.bench

        "crc32" ->
            Just Crc32.bench

        "base64" ->
            Just Base64.bench

        "utf8-bytes" ->
            Just Utf8Bytes.bench

        "json-shapes" ->
            Just JsonShapes.bench

        "json-decoders" ->
            Just JsonDecoders.bench

        "json-parser" ->
            Just JsonParser.bench

        "sexpr" ->
            Just SExpr.bench

        "dict-algebra" ->
            Just DictAlgebra.bench

        "dict-int" ->
            Just DictKeys.benchInt

        "dict-string" ->
            Just DictKeys.benchString

        "dict-tuple" ->
            Just DictKeys.benchTuple

        "set-algebra" ->
            Just SetAlgebra.bench

        "set-distinct" ->
            Just SetDistinct.bench

        "shuffle-sort" ->
            Just ShuffleSort.bench

        "array-build" ->
            Just ArrayBuild.bench

        "csv-split" ->
            Just CsvSplit.bench

        "string-append" ->
            Just StringBuild.benchAppend

        "string-join" ->
            Just StringBuild.benchJoin

        "string-concat" ->
            Just StringBuild.benchConcat

        "prng" ->
            Just Prng.bench

        "popcount" ->
            Just Popcount.bench

        "binary-format" ->
            Just BinaryFormat.bench

        "adler32" ->
            Just Adler32.bench

        "json-dict" ->
            Just JsonDict.bench

        "json-encode" ->
            Just JsonEncode.bench

        "csv-parser" ->
            Just CsvParser.bench

        "lexer" ->
            Just Lexer.bench

        "list-walk-map" ->
            Just ListOrigin.benchMap

        "list-walk-take" ->
            Just ListOrigin.benchTake

        "bytes-f32-rows" ->
            Just BytesRows.benchF32

        "bytes-u8-rows" ->
            Just BytesRows.benchU8

        "decoded-snapshot" ->
            Just DecodedSnapshot.bench

        "bytes-frame" ->
            Just BytesFrame.bench

        "bytes-frame-prefixed" ->
            Just BytesFrame.benchPrefixed

        "string-callbacks" ->
            Just StringCallbacks.bench

        "dict-char-pairs" ->
            Just PairKeys.benchCharPairs

        "set-float-pairs" ->
            Just PairKeys.benchFloatPairs

        "kernel-callbacks" ->
            Just KernelCallbacks.bench

        "hot-lambda" ->
            Just HotLambda.bench

        "ctor-wrapper" ->
            Just CtorLoops.benchWrapper

        "ctor-maybe" ->
            Just CtorLoops.benchMaybe

        "ctor-step" ->
            Just CtorLoops.benchStep

        "ctor-tokens" ->
            Just CtorLoops.benchTokens

        "ctor-sret" ->
            Just CtorLoops.benchSret

        "ctor-known" ->
            Just CtorLoops.benchKnown

        "dict-union-small" ->
            Just DictAlgebra.benchUnionSmall

        "dict-longkey" ->
            Just TypeKeys.benchDictLongKey

        "intern-cached-hash" ->
            Just TypeKeys.benchInternCached

        "intern-rehash" ->
            Just TypeKeys.benchInternRehash

        "string-eq-prefix" ->
            Just StringCompare.benchEqPrefix

        "string-eq-same" ->
            Just StringCompare.benchEqSame

        "string-compare-prefix" ->
            Just StringCompare.benchComparePrefix

        "string-search-contains-flat" ->
            Just (StringSearch.benchContains StringSearch.Flat)

        "string-search-contains-utf8" ->
            Just (StringSearch.benchContains StringSearch.Utf8)

        "string-search-contains-rope" ->
            Just (StringSearch.benchContains StringSearch.Rope)

        "string-search-indexes-flat" ->
            Just (StringSearch.benchIndexes StringSearch.Flat)

        "string-search-indexes-utf8" ->
            Just (StringSearch.benchIndexes StringSearch.Utf8)

        "string-search-indexes-rope" ->
            Just (StringSearch.benchIndexes StringSearch.Rope)

        "string-search-split-flat" ->
            Just (StringSearch.benchSplit StringSearch.Flat)

        "string-search-split-utf8" ->
            Just (StringSearch.benchSplit StringSearch.Utf8)

        "string-search-split-rope" ->
            Just (StringSearch.benchSplit StringSearch.Rope)

        "string-search-affix-flat" ->
            Just (StringSearch.benchAffix StringSearch.Flat)

        "string-search-affix-utf8" ->
            Just (StringSearch.benchAffix StringSearch.Utf8)

        "string-search-affix-rope" ->
            Just (StringSearch.benchAffix StringSearch.Rope)

        "string-search-rope-tiny-leaves" ->
            Just StringSearch.benchRopeTinyLeaves

        "string-html-scan" ->
            Just StringSearch.benchHtmlScan

        "string-slice-walk" ->
            Just StringInPlace.benchSliceWalk

        "string-eq-mixed" ->
            Just StringInPlace.benchEqMixed

        "dc-string-map-filter" ->
            Just DirectCallKernels.benchStringMapFilter

        "dc-array-map-int" ->
            Just DirectCallKernels.benchArrayMapInt

        "dc-array-map-float" ->
            Just DirectCallKernels.benchArrayMapFloat

        "dc-array-map-boxed" ->
            Just DirectCallKernels.benchArrayMapBoxed

        "dc-sortwith" ->
            Just DirectCallKernels.benchSortWith

        "dc-sortby-int" ->
            Just DirectCallKernels.benchSortByInt

        "dc-sortby-float" ->
            Just DirectCallKernels.benchSortByFloat

        "dc-sortby-string" ->
            Just DirectCallKernels.benchSortByString

        "dc-list-mapn" ->
            Just DirectCallKernels.benchListMapN

        "dc-list-mapn-float" ->
            Just DirectCallKernels.benchListMapNFloat

        "dc-regex-replace" ->
            Just DirectCallKernels.benchRegexReplace

        "dc-json-list-map5" ->
            Just DirectCallKernels.benchJsonListMap5

        "dc-json-array-dict" ->
            Just DirectCallKernels.benchJsonArrayDict

        "jp-coord-build" ->
            Just JsonPhases.coordBuild

        "jp-coord-encode" ->
            Just JsonPhases.coordEncode

        "jp-coord-parse" ->
            Just JsonPhases.coordParse

        "jp-coord-decode" ->
            Just JsonPhases.coordDecode

        "jp-coord-decode-value" ->
            Just JsonPhases.coordDecodeValue

        "jr-rows-parse" ->
            Just JsonPhases.rowsParse

        "jr-rows-decode" ->
            Just JsonPhases.rowsDecode

        "jr-rows-decode-value" ->
            Just JsonPhases.rowsDecodeValue

        "jr-rows-field" ->
            Just JsonPhases.rowsField

        "array-foldr-int" ->
            Just ArrayCallbacks.benchFoldrInt

        "array-foldl-float" ->
            Just ArrayCallbacks.benchFoldlFloat

        "array-foldl-boxed-acc" ->
            Just ArrayCallbacks.benchFoldlBoxedAcc

        "array-map-string" ->
            Just ArrayCallbacks.benchMapString

        "array-map-char" ->
            Just ArrayCallbacks.benchMapChar

        "array-map-captured" ->
            Just ArrayCallbacks.benchMapCaptured

        "array-map-unknown" ->
            Just ArrayCallbacks.benchMapUnknown

        "array-get-32" ->
            Just ArrayRead.benchGet32

        "array-get-1k" ->
            Just ArrayRead.benchGet1k

        "array-get-1m" ->
            Just ArrayRead.benchGet1m

        "array-get-1m-float" ->
            Just ArrayRead.benchGet1mFloat

        "array-get-1m-boxed" ->
            Just ArrayRead.benchGet1mBoxed

        "array-get-seq-1m" ->
            Just ArrayRead.benchGetSeq1m

        "array-bsearch-1m" ->
            Just ArrayRead.benchBsearch1m

        _ ->
            Nothing


{-| The worker. It keeps no state, and it runs the workload in the same update that receives the
request.
-}
main : Program () () { name : String, size : Int }
main =
    Platform.worker
        { init = \_ -> ( (), Cmd.none )
        , update =
            \request model ->
                ( model
                , fromBench (Maybe.map (\run -> run request.size) (bench request.name))
                )
        , subscriptions = \_ -> toBench identity
        }
