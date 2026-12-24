module Bench exposing (main)

{-| This program times pure computation, to show how fast compiled Elm code runs. The computations do
no IO, and they are timed from inside the running program.

    eco make src/Bench.elm --output=bench && ./bench
    or: eco run src/Bench.elm
    ./bench fib sort                     # only these workloads
    ./bench mandelbrot=800               # a different size
    ./bench --warmup 10 --runs 25        # more samples
    ./bench --list                       # the workloads and what each one stresses
    ./bench --print nbody=1000           # a workload's standard benchmark output, untimed
    ./bench --json                       # the results as JSON (what run.mjs reads)
    ./bench --list --json                # the workloads as JSON
    ./bench --native-sizes               # every workload at its native size

A _workload_ is a function `Int -> Bool`: it does its work at the given size, checks its own result
and returns whether the check passed. What it does and how it checks are described in the module that
defines it. The checks differ in strength, and some hold only for certain sizes.

A workload runs `--warmup` times untimed and then `--runs` times timed, with the check inside the
timed part. The table shows the median, fastest and mean timed run in milliseconds, read from a clock
with a resolution of 1 ms. `--json` also gives the time of each timed run, in the order they ran
(`timesMs`).

The program exits with status 1 if a timed run fails its check, and with status 2 if it cannot make
sense of its arguments. The results of the warm-up runs are ignored.

Each workload has two default sizes. The _JavaScript size_ is meant for runs whose times are
compared with those of JavaScript, and the _native size_ for runs without JavaScript. The JavaScript
size is used unless `--native-sizes` is given, and `NAME=SIZE` overrides either.

The chosen workloads run one after another in this one program, so a workload's times can depend on
what ran before it, through the state of the heap for one.

Some workloads are standard benchmarks with a defined text output. `--print` writes that text for
each workload named, so that it can be compared with a reference. A workload without such a text is
run once, and `ok` or `WRONG` is printed. A failed check does not change the exit status here.

-}

import Adler32
import ArrayBuild
import ArrayCallbacks
import ArrayRead
import Base64
import BinaryFormat
import CallbackShapes
import KernelInline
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
import HashCons
import Fasta
import Fib
import FlatArrayCallbacks
import FlatArrayRead
import FloatSum
import FloodFill
import FloydWarshall
import CtorLoops
import HotLambda
import Json.Encode as Encode
import JsonCoords
import JsonDecoders
import JsonDict
import JsonEncode
import JsonParser
import JsonAutoBench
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
import ListSpans
import Lru
import Mandelbrot
import MatMul
import MerkleTrees
import NBody
import NQueens
import NSieve
import NSieveBits
import PairKeys
import Popcount
import Prng
import RevComp
import SExpr
import SeqDictAlgebra
import SeqDictKeys
import KvOps
import SeqDictOps
import SeqLargeKeys
import SeqSetOps
import SetAlgebra
import SetDistinct
import Sha256
import ShuffleSort
import Sort
import SpectralNorm
import Stream
import StringBuild
import StringCallbacks
import StringCompare
import StringInPlace
import StringSearch
import StringSpans
import Sudoku
import System
import Task exposing (Task)
import Time
import TypeKeys
import UnicodeString
import Utf8Bytes
import WordFreq



-- WORKLOADS


{-| A benchmark and what is needed to list and run it.

`bench` does the work at a given size and returns whether its check passed. `size` is the default
JavaScript size and `nativeSize` the default native size, as the module docstring describes them; some
workloads have the same number for both. What a size counts depends on the workload, and `about`
often says it.

`output` returns the benchmark's standard text output at a given size. It is `Nothing` for a workload
that has none.

-}
type alias Workload =
    { name : String
    , about : String
    , bench : Int -> Bool
    , size : Int
    , nativeSize : Int
    , output : Maybe (Int -> String)
    }


{-| All the workloads that can be chosen: the portable ones, then the eco-only ones.
-}
workloads : List Workload
workloads =
    portableWorkloads ++ ecoOnlyWorkloads


{-| The workloads that use none of eco's own packages, so that the official Elm compiler can build
them too. `ElmBench` runs most of them as compiled by it.
-}
portableWorkloads : List Workload
portableWorkloads =
    [ Workload "fib" "naive recursion: calls and integer arithmetic" Fib.bench 38 39 Nothing
    , Workload "binary-trees" "allocation and GC churn: trees of depth 14, size times" BinaryTrees.bench 1100 1100 Nothing
    , Workload "list-map" "range, map, sum" ListMap.bench 2000000 2600000 Nothing
    , Workload "list-filter" "range, filter, sum" ListFilter.bench 2000000 2600000 Nothing
    , Workload "list-fold" "range, fold" ListFold.bench 3000000 4400000 Nothing
    , Workload "dict" "Dict build, lookup and fold" DictOps.bench 350000 350000 Nothing
    , Workload "mandelbrot" "float arithmetic on a size x size grid" Mandelbrot.bench 2200 2200 Nothing
    , Workload "sort" "List.sort of pseudo-random Ints" Sort.bench 600000 940000 Nothing
    , Workload "float-sum" "List Float map and fold" FloatSum.bench 1000000 1800000 Nothing
    , Workload "nbody" "planet simulation: Float records, size steps" NBody.bench 100000 440000 (Just NBody.output)
    , Workload "spectral-norm" "power method on a size x size matrix: Float loops" SpectralNorm.bench 1000 1400 (Just SpectralNorm.output)
    , Workload "fannkuch-redux" "pancake flips over every permutation of size items" FannkuchRedux.bench 9 9 (Just FannkuchRedux.output)
    , Workload "nsieve" "three sieves of Eratosthenes on Array Bool" NSieve.bench 5 5 (Just NSieve.output)
    , Workload "merkletrees" "hashed binary trees of depth up to size" MerkleTrees.bench 16 16 (Just MerkleTrees.output)
    , Workload "lru" "100-entry LRU cache on Dict, size rounds" Lru.bench 120000 120000 (Just Lru.output)
    , Workload "fasta" "generate 10 x size DNA characters as text" Fasta.bench 350000 350000 (Just Fasta.output)
    , Workload "nqueens" "count the solutions on a size x size board" NQueens.bench 12 12 Nothing
    , Workload "k-nucleotide" "Dict String Int counts of k-mers in fasta's output" KNucleotide.bench 9000 9000 (Just KNucleotide.output)
    , Workload "life" "Game of Life from an R-pentomino: Set and Dict of (Int, Int)" Life.bench 700 700 Nothing
    , Workload "brainfuck" "interpreter on Array Int, size runs of a 965k-step program" Brainfuck.bench 4 4 (Just Brainfuck.output)
    , Workload "revcomp" "reverse-complement fasta's output: String.reverse and map" RevComp.bench 70000 130000 (Just RevComp.output)
    , Workload "sha256" "SHA-256 hash chain of size digests: Bitwise on 32-bit words" Sha256.bench 5000 22000 (Just Sha256.output)
    , Workload "bytes-static" "encode and decode size records, decoder known at compile time" BytesCodec.benchStatic 500000 1100000 Nothing
    , Workload "bytes-dynamic" "the same, decoder chosen at run time" BytesCodec.benchDynamic 500000 840000 Nothing
    , Workload "json" "encode, decode and average size coordinate objects" JsonCoords.bench 90000 25000 Nothing
    , Workload "expr-parser" "elm/parser: parse and evaluate size expressions of 1,000 numbers" ExprParser.bench 160 160 Nothing
    , Workload "dijkstra" "shortest paths on a size x size grid: Dict of (Int, Int)" Dijkstra.bench 240 240 Nothing
    , Workload "word-freq" "word counts of size words: String.words and Dict String Int" WordFreq.bench 220000 220000 Nothing
    , Workload "sudoku" "solve size puzzles: Set Int candidates, propagation and search" Sudoku.bench 340 340 Nothing
    , Workload "flood-fill" "flood fill of a size x size grid: Set (Int, Int)" FloodFill.bench 300 400 Nothing
    , Workload "matmul" "multiply two size x size Array (Array Float)" MatMul.bench 165 250 Nothing
    , Workload "floyd-warshall" "all-pairs shortest paths on a flat Array Int, size nodes" FloydWarshall.bench 130 200 Nothing
    , Workload "levenshtein" "edit distance of size pairs of ~300-character strings" Levenshtein.bench 70 70 Nothing
    , Workload "unicode-string" "String functions on size words of non-ASCII text" UnicodeString.bench 52000 85000 Nothing
    , Workload "nsieve-bits" "nsieve with flags packed 32 to an Int: Bitwise" NSieveBits.bench 5 5 Nothing
    , Workload "crc32" "CRC-32 of size bytes: Bitwise and a table lookup" Crc32.bench 1000000 2400000 Nothing
    , Workload "base64" "Base64 encode and decode size bytes" Base64.bench 190000 770000 Nothing
    , Workload "utf8-bytes" "Encode.string and Decode.string of size code points" Utf8Bytes.bench 500000 1300000 Nothing
    , Workload "json-shapes" "canada, twitter and citm-shaped JSON round trips, scaled by size" JsonShapes.bench 6000 6000 Nothing
    , Workload "json-decoders" "andMap, andThen, oneOf and lazy decoders over size items" JsonDecoders.bench 35000 10000 Nothing
    , Workload "json-parser" "elm/parser JSON parser on json's document of size objects" JsonParser.bench 10000 10000 Nothing
    , Workload "sexpr" "read and evaluate size Lisp programs with elm/parser" SExpr.bench 230 230 Nothing
    , Workload "dict-algebra" "Dict union, intersect, diff and merge over size keys" DictAlgebra.bench 56000 56000 Nothing
    , Workload "dict-int" "Dict build and lookup of size Int keys" DictKeys.benchInt 200000 200000 Nothing
    , Workload "dict-string" "the same with String keys" DictKeys.benchString 130000 130000 Nothing
    , Workload "dict-tuple" "the same with (Int, Int) keys" DictKeys.benchTuple 150000 150000 Nothing
    , Workload "set-algebra" "Set union, intersect, diff and filter over size members" SetAlgebra.bench 70000 70000 Nothing
    , Workload "set-distinct" "Set.fromList of size values, mostly duplicates" SetDistinct.bench 230000 230000 Nothing
    , Workload "shuffle-sort" "Fisher-Yates shuffle of an Array of size, then List.sort" ShuffleSort.bench 210000 210000 Nothing
    , Workload "array-build" "Array.push size elements, then slice and append rounds" ArrayBuild.bench 140000 510000 Nothing
    , Workload "csv-split" "String.split CSV: size documents of 400 rows" CsvSplit.bench 800 800 Nothing
    , Workload "string-append" "build text from size pieces with ++" StringBuild.benchAppend 300000 300000 Nothing
    , Workload "string-join" "the same with String.join" StringBuild.benchJoin 300000 300000 Nothing
    , Workload "string-concat" "the same with String.concat" StringBuild.benchConcat 250000 250000 Nothing
    , Workload "prng" "xorshift32 and xorshift128, size steps: Bitwise" Prng.bench 2000000 30000000 Nothing
    , Workload "popcount" "popcount, trailing zeros and bit reversal over 0 .. size-1" Popcount.bench 1200000 2800000 Nothing
    , Workload "binary-format" "encode and decode a chunked binary file of size chunks" BinaryFormat.bench 13000 13000 Nothing
    , Workload "adler32" "Adler-32 of size bytes, read with Decode.loop" Adler32.bench 1000000 1800000 Nothing
    , Workload "json-dict" "Decode.dict and keyValuePairs over an object of size keys" JsonDict.bench 43000 43000 Nothing
    , Workload "json-encode" "Encode.encode 0 and 4 of size nested objects" JsonEncode.bench 7000 7000 Nothing
    , Workload "csv-parser" "elm/parser CSV: size documents of 400 rows" CsvParser.bench 340 340 Nothing
    , Workload "lexer" "elm/parser lexer: size documents of 600 tokens" Lexer.bench 125 125 Nothing
    , Workload "list-indexed-map" "List.indexedMap over 20,000 Ints, a List.range and a foldl-consed list alternately (both chunked natively; on the JVM the List.range is chunked, the foldl-consed list cons cells), size rounds" ListSpans.benchIndexedMap 250 250 Nothing
    , Workload "list-filter-map" "List.filterMap keeping a third of 20,000 Ints, a List.range and a foldl-consed list alternately (both chunked natively; on the JVM the List.range is chunked, the foldl-consed list cons cells), size rounds" ListSpans.benchFilterMap 500 500 Nothing
    , Workload "list-foldr" "List.foldr with an order-dependent step over 20,000 Ints, a List.range and a foldl-consed list alternately (both chunked natively; on the JVM the List.range is chunked, the foldl-consed list cons cells), size rounds" ListSpans.benchFoldr 800 800 Nothing
    , Workload "list-prepend-append" "[ i ] ++ acc and [ i, i ] ++ acc, size times, onto a 20,000-Int cons spine, summed" ListSpans.benchPrependAppend 2000000 2000000 Nothing
    , Workload "list-append" "++ of a 20,000-Int List.range and a 20,000-Int foldl-consed list (both chunked natively; on the JVM the List.range is chunked, the foldl-consed list cons cells), both orders, summed, size rounds" ListSpans.benchAppend 500 500 Nothing
    , Workload "list-reverse" "List.reverse of 20,000 Ints, a List.range and a foldl-consed list alternately (both chunked natively; on the JVM the List.range is chunked, the foldl-consed list cons cells), size rounds" ListSpans.benchReverse 900 900 Nothing
    , Workload "list-take-drop" "List.take and drop of half of 20,000 Ints, a List.range and a foldl-consed list alternately (both chunked natively; on the JVM the List.range is chunked, the foldl-consed list cons cells), size rounds" ListSpans.benchTakeDrop 1500 1500 Nothing
    , Workload "list-length" "List.length of a 20,000-Int List.range and a 20,000-Int foldl-consed list (both chunked natively; on the JVM the List.range is chunked, the foldl-consed list cons cells), size rounds" ListSpans.benchLength 1400 1400 Nothing
    , Workload "list-map-cons" "List.map over a 20,000-Int foldl-consed list (chunked natively, cons cells on the JVM), summed, size rounds" ListSpans.benchMapCons 500 500 Nothing
    , Workload "list-short" "1,000 lists of 4-32 Ints mapped, filtered and folded per round, size rounds" ListSpans.benchShort 160 160 Nothing
    , Workload "list-walk-map" "dot product walked size times over a List Float from List.map" ListOrigin.benchMap 160000 160000 Nothing
    , Workload "list-walk-take" "the same over an equal list from List.take" ListOrigin.benchTake 160000 160000 Nothing
    , Workload "bytes-f32-rows" "encode and decode size rows of 384 float32s, a loop per row" BytesRows.benchF32 1000 3200 Nothing
    , Workload "bytes-u8-rows" "the same with unsignedInt8s" BytesRows.benchU8 1200 3500 Nothing
    , Workload "decoded-snapshot" "decode size records into a Dict String of records, all live" DecodedSnapshot.bench 5500 11000 Nothing
    , Workload "bytes-frame" "encode a scene of 2,000 16-byte records size times: sequence (List.map f xs)" BytesFrame.bench 1000 15000 Nothing
    , Workload "bytes-frame-prefixed" "the same with a u32 length before the records" BytesFrame.benchPrefixed 830 15000 Nothing
    , Workload "string-callbacks" "String.foldl, any, all, filter and map over 2,000 short words, size passes" StringCallbacks.bench 150 150 Nothing
    , Workload "dict-char-pairs" "bigram counts of size characters in a Dict (Char, Char) Int" PairKeys.benchCharPairs 1000000 1000000 Nothing
    , Workload "set-float-pairs" "Set.fromList of size (Float, Float) points, a quarter distinct" PairKeys.benchFloatPairs 600000 600000 Nothing
    , Workload "kernel-callbacks" "List.sortBy, Array.initialize/map/foldl and List.map2 over size elements" KernelCallbacks.bench 300000 820000 Nothing
    , Workload "hot-lambda" "size calls that build capture-free functions for List.map/filter/foldl" HotLambda.bench 2000000 4100000 Nothing
    , Workload "ctor-wrapper" "size iterations through two one-constructor wrappers, Total Int and Label String" CtorLoops.benchWrapper 10000000 88000000 Nothing
    , Workload "ctor-maybe" "size iterations that get, andThen and match a Maybe of a record" CtorLoops.benchMaybe 10000000 35000000 Nothing
    , Workload "ctor-step" "a Continue s | Finish a driver run for size steps over a record state" CtorLoops.benchStep 10000000 41000000 Nothing
    , Workload "ctor-tokens" "a list of size tokens of a four-constructor type, built and scored" CtorLoops.benchTokens 2000000 2000000 Nothing
    , Workload "ctor-sret" "digit count and sum of 0 .. size-1 by a recursion returning a Pair Int Int" CtorLoops.benchSret 3000000 7300000 Nothing
    , Workload "ctor-known" "size iterations of a case on Rect and Square values built in place" CtorLoops.benchKnown 10000000 27000000 Nothing
    , Workload "dict-union-small" "Dict union of 64 small dicts into one of size keys, and diff by 64 small ones" DictAlgebra.benchUnionSmall 200000 200000 Nothing
    , Workload "dict-longkey" "Dict String build and lookup of size 190-character member-key Strings" TypeKeys.benchDictLongKey 40000 40000 Nothing
    , Workload "intern-cached-hash" "hash-cons size type trees, each node's hash stored when it is built" TypeKeys.benchInternCached 40000 40000 Nothing
    , Workload "intern-rehash" "the same, each node's hash recomputed by walking it at every probe" TypeKeys.benchInternRehash 9200 20000 Nothing
    , Workload "string-eq-prefix" "== of 2,000 distinct 4,000-character keys sharing all but their last 6, size rounds" StringCompare.benchEqPrefix 400 5500 Nothing
    , Workload "string-eq-same" "== of the same keys with equal copies, size rounds" StringCompare.benchEqSame 300 300 Nothing
    , Workload "string-compare-prefix" "List.sort of size 2,000-character keys sharing all but their last 6" StringCompare.benchComparePrefix 30000 45000 Nothing
    , Workload "string-search-contains-flat" "String.contains of 4 needles (early, late, absent) in a 1 Mi-unit haystack, size rounds, a UTF-16 String" (StringSearch.benchContains StringSearch.Flat) 170 620 Nothing
    , Workload "string-search-contains-utf8" "String.contains of 4 needles (early, late, absent) in a 1 Mi-unit haystack, size rounds, a UTF-8 String" (StringSearch.benchContains StringSearch.Utf8) 100 1100 Nothing
    , Workload "string-search-contains-rope" "String.contains of 4 needles (early, late, absent) in a 1 Mi-unit haystack, size rounds, a rope of 4 Ki-unit chunks" (StringSearch.benchContains StringSearch.Rope) 170 970 Nothing
    , Workload "string-search-indexes-flat" "String.indexes of 4 needles (1-8 units) in a 1 Mi-unit haystack, size rounds, a UTF-16 String" (StringSearch.benchIndexes StringSearch.Flat) 2700 600 Nothing
    , Workload "string-search-indexes-utf8" "String.indexes of 4 needles (1-8 units) in a 1 Mi-unit haystack, size rounds, a UTF-8 String" (StringSearch.benchIndexes StringSearch.Utf8) 2400 1100 Nothing
    , Workload "string-search-indexes-rope" "String.indexes of 4 needles (1-8 units) in a 1 Mi-unit haystack, size rounds, a rope of 4 Ki-unit chunks" (StringSearch.benchIndexes StringSearch.Rope) 2900 600 Nothing
    , Workload "string-search-split-flat" "String.split on | of a 1 Mi-unit haystack, size rounds, a UTF-16 String" (StringSearch.benchSplit StringSearch.Flat) 4900 1400 Nothing
    , Workload "string-search-split-utf8" "String.split on | of a 1 Mi-unit haystack, size rounds, a UTF-8 String" (StringSearch.benchSplit StringSearch.Utf8) 2500 4600 Nothing
    , Workload "string-search-split-rope" "String.split on | of a 1 Mi-unit haystack, size rounds, a rope of 4 Ki-unit chunks" (StringSearch.benchSplit StringSearch.Rope) 5400 2900 Nothing
    , Workload "string-search-affix-flat" "startsWith/endsWith with 16- and 1,024-unit affixes on a 1 Mi-unit haystack, size rounds, a UTF-16 String" (StringSearch.benchAffix StringSearch.Flat) 180 55000 Nothing
    , Workload "string-search-affix-utf8" "startsWith/endsWith with 16- and 1,024-unit affixes on a 1 Mi-unit haystack, size rounds, a UTF-8 String" (StringSearch.benchAffix StringSearch.Utf8) 180 130000 Nothing
    , Workload "string-search-affix-rope" "startsWith/endsWith with 16- and 1,024-unit affixes on a 1 Mi-unit haystack, size rounds, a rope of 4 Ki-unit chunks" (StringSearch.benchAffix StringSearch.Rope) 200 38000 Nothing
    , Workload "string-search-rope-tiny-leaves" "String.indexes and contains on a 1 Mi-unit rope of 16,384 64-unit chunks, size rounds" StringSearch.benchRopeTinyLeaves 150 150 Nothing
    , Workload "string-html-scan" "indexes, split, startsWith and contains over a page of 8,000 elements built by ++, size rounds" StringSearch.benchHtmlScan 62 62 Nothing
    , Workload "string-slice-walk" "walk a 256 Ki-unit String by left/dropLeft, slice and uncons, size rounds" StringInPlace.benchSliceWalk 1800 600 Nothing
    , Workload "string-fold-unicode" "String.foldl and foldr over 400 words, a third non-ASCII, size passes" StringSpans.benchFoldUnicode 2500 2500 Nothing
    , Workload "string-map-filter" "String.map and filter over 400 words, a third non-ASCII, size passes" StringSpans.benchMapFilter 1000 1000 Nothing
    , Workload "string-slice-small" "String.slice of 24 units at 674 offsets of a 64 Ki-unit String, size passes" StringSpans.benchSliceSmall 2500 2500 Nothing
    , Workload "string-slice-large" "String.slice of 600 units at 670 offsets of a 64 Ki-unit String, size passes" StringSpans.benchSliceLarge 2600 2600 Nothing
    , Workload "string-reverse" "String.reverse of 400 words, a third non-ASCII, size passes" StringSpans.benchReverse 3500 3500 Nothing
    , Workload "parser-chomp" "elm/parser chompWhile lexing of a 600-token document, size runs" StringSpans.benchParserChomp 600 600 Nothing
    , Workload "string-fold-cons" "String.foldl (::) [] over a 90 Ki-unit large String, a slice of it and a large ASCII String, size passes" StringSpans.benchFoldCons 70 70 Nothing
    , Workload "string-rope-thrash-parse" "size short Parser.run symbol checks alternating between two 40 Ki-unit rope sources" StringSpans.benchRopeThrashParse 40000 40000 Nothing
    , Workload "string-rope-thrash-any" "size String.any calls decided by the first Char, alternating between two 40 Ki-unit ropes" StringSpans.benchRopeThrashAny 50000 50000 Nothing
    , Workload "string-eq-mixed" "== and compare of a 1 Mi-unit text as a rope, UTF-8 and a slice, size rounds" StringInPlace.benchEqMixed 10 110 Nothing    , Workload "dc-string-map-filter" "String.map, filter, any and all over size * 1,000 characters" DirectCallKernels.benchStringMapFilter 3400 7500 Nothing
    , Workload "dc-array-map-int" "Array.initialize, map and indexedMap over size Ints" DirectCallKernels.benchArrayMapInt 1000000 1600000 Nothing
    , Workload "dc-array-map-float" "Array.initialize, map and indexedMap over size Floats" DirectCallKernels.benchArrayMapFloat 1000000 2300000 Nothing
    , Workload "dc-array-map-boxed" "Array.initialize, map and indexedMap over size records" DirectCallKernels.benchArrayMapBoxed 1000000 1400000 Nothing
    , Workload "dc-sortwith" "List.sortWith on a record field of size records" DirectCallKernels.benchSortWith 200000 200000 Nothing
    , Workload "dc-sortby-int" "List.sortBy an Int field of size records" DirectCallKernels.benchSortByInt 280000 580000 Nothing
    , Workload "dc-sortby-float" "List.sortBy a Float field of size records" DirectCallKernels.benchSortByFloat 280000 560000 Nothing
    , Workload "dc-sortby-string" "List.sortBy a String field of size records" DirectCallKernels.benchSortByString 230000 230000 Nothing
    , Workload "dc-list-mapn" "List.map2, map3, map4 and map5 over size Ints" DirectCallKernels.benchListMapN 550000 1000000 Nothing
    , Workload "dc-list-mapn-float" "List.map2, map3 and map5 over size Floats" DirectCallKernels.benchListMapNFloat 600000 1000000 Nothing
    , Workload "dc-regex-replace" "Regex.replace with a function over size * 200 words" DirectCallKernels.benchRegexReplace 9000 9000 Nothing
    , Workload "dc-json-list-map5" "decode a 20,000-element list of 5-field objects with map5, size rounds" DirectCallKernels.benchJsonListMap5 18 4 Nothing
    , Workload "dc-json-array-dict" "decode 20,000 pairs with dict (map2 ...) and array (map2 ...), size rounds" DirectCallKernels.benchJsonArrayDict 8 8 Nothing
    , Workload "jp-coord-build" "build size coordinate objects with Json.Encode" JsonPhases.coordBuild 90000 90000 Nothing
    , Workload "jp-coord-encode" "Json.Encode.encode a document of size coordinate objects" JsonPhases.coordEncode 90000 90000 Nothing
    , Workload "jp-coord-parse" "encode, then parse the document to a Value" JsonPhases.coordParse 90000 90000 Nothing
    , Workload "jp-coord-decode" "encode, then decode the document with field, list and map3" JsonPhases.coordDecode 90000 90000 Nothing
    , Workload "jp-coord-decode-value" "decodeValue straight on the Json.Encode-built document" JsonPhases.coordDecodeValue 90000 90000 Nothing
    , Workload "jr-rows-parse" "parse dc-json-list-map5's rows to a Value, size times" JsonPhases.rowsParse 18 18 Nothing
    , Workload "jr-rows-decode" "decode the rows' text with list (map5 ...), size times" JsonPhases.rowsDecode 18 18 Nothing
    , Workload "jr-rows-decode-value" "decode the parsed rows with list (map5 ...), size times" JsonPhases.rowsDecodeValue 18 18 Nothing
    , Workload "jr-rows-field" "decode the parsed rows with list (field \"id\" int), size times" JsonPhases.rowsField 18 18 Nothing
    , Workload "array-foldr-int" "Array.foldr with a lambda and with (+), and Array.toList, over size Ints, ten passes" ArrayCallbacks.benchFoldrInt 400000 800000 Nothing
    , Workload "array-foldl-float" "Array.foldl with a Float accumulator over size Floats, ten passes" ArrayCallbacks.benchFoldlFloat 3500000 2200000 Nothing
    , Workload "array-foldl-boxed-acc" "Array.foldl with a record accumulator over size Ints, ten passes" ArrayCallbacks.benchFoldlBoxedAcc 1500000 2000000 Nothing
    , Workload "array-map-string" "Array.map String.length over size Strings, summed, ten passes" ArrayCallbacks.benchMapString 1000000 900000 Nothing
    , Workload "array-map-char" "Array.map to upper case over an Array Char of size letters, counted, ten passes" ArrayCallbacks.benchMapChar 800000 900000 Nothing
    , Workload "array-map-captured" "Array.map and indexedMap with capturing lambdas over size Ints, summed, ten passes" ArrayCallbacks.benchMapCaptured 800000 600000 Nothing
    , Workload "array-map-unknown" "Array.map with each of three functions from a list over size Ints, ten rounds" ArrayCallbacks.benchMapUnknown 1000000 700000 Nothing
    , Workload "array-get-32" "size Array.get reads of 32 Ints (all in the tail), summed" ArrayRead.benchGet32 20000000 20000000 Nothing
    , Workload "array-get-1k" "size Array.get reads of 1,024 Ints, scattered, summed" ArrayRead.benchGet1k 20000000 20000000 Nothing
    , Workload "array-get-1m" "size Array.get reads of 1,000,000 Ints, scattered, summed" ArrayRead.benchGet1m 2000000 4000000 Nothing
    , Workload "array-get-1m-float" "size Array.get reads of 1,000,000 Floats, scattered, summed" ArrayRead.benchGet1mFloat 2000000 4000000 Nothing
    , Workload "array-get-1m-boxed" "size Array.get reads of 1,000,000 records, scattered, summed" ArrayRead.benchGet1mBoxed 2000000 4000000 Nothing
    , Workload "array-get-seq-1m" "size Array.get reads of 1,000,000 Ints in index order, summed" ArrayRead.benchGetSeq1m 10000000 20000000 Nothing
    , Workload "array-bsearch-1m" "size binary searches with Array.get in 1,000,000 sorted Ints" ArrayRead.benchBsearch1m 2000000 2000000 Nothing
    , Workload "cb-list-accessor" "List.map .v over 20,000 records, a foldl-consed list and its double reverse alternately (both chunked natively; cons cells and a chunk on the JVM), summed, size rounds" CallbackShapes.benchListAccessor 900 900 Nothing
    , Workload "cb-list-any-kernel" "List.any isNaN over 20,000 Floats, none NaN, size rounds" CallbackShapes.benchListAnyKernel 1400 1400 Nothing
    , Workload "cb-list-filter-pap" "List.filter (String.startsWith p) over 20,000 decimal strings, size rounds" CallbackShapes.benchListFilterPap 450 450 Nothing
    , Workload "cb-list-map2-kernel" "List.map2 (+) over two 20,000-Int lists, summed, size rounds" CallbackShapes.benchListMap2Kernel 700 700 Nothing
    , Workload "cb-array-filter-kernel" "Array.filter isInfinite over 20,000 Floats, size rounds" CallbackShapes.benchArrayFilterKernel 1800 1800 Nothing
    , Workload "cb-string-map-kernel" "String.map Char.toUpper over 20,000 letters, size rounds" CallbackShapes.benchStringMapKernel 800 800 Nothing
    , Workload "cb-string-filter-char" "String.filter ((/=) sep) over 20,000 characters, sep a Char variable, size rounds" CallbackShapes.benchStringFilterCharPap 1000 1000 Nothing
    , Workload "cb-bytes-map-lambda" "two fused one-byte decodes with capturing map lambdas, size rounds" CallbackShapes.benchBytesMapLambda 10000000 10000000 Nothing
    , Workload "ki-compare-list" "size updates of a Dict keyed by three-Int lists, every comparison compare on two lists" KernelInline.benchCompareList 200000 200000 Nothing
    , Workload "ki-starts-with" "String.startsWith and String.endsWith over 20,000 ASCII and UTF-16 names, size rounds" KernelInline.benchStartsWith 60 60 Nothing
    , Workload "ki-char-case" "Char.toUpper and Char.toLower of 20,000 ASCII letters, size rounds" KernelInline.benchCharCase 1500 1500 Nothing
    , Workload "ki-string-case" "String.toLower of 20,000 short ASCII words, size rounds" KernelInline.benchStringCase 120 120 Nothing
    , Workload "ki-string-to-int" "String.toInt of 20,000 decimal Strings and words, size rounds" KernelInline.benchStringToInt 250 250 Nothing
    , Workload "ki-string-cons" "String.cons and String.fromChar of 20,000 letters on short Strings, size rounds" KernelInline.benchStringCons 120 120 Nothing
    ]


{-| The workloads whose modules use eco/system or eco/experimental, which the official Elm compiler
cannot build.

Many do the work of a portable workload on another container, such as a `FlatArray` in place of an
`Array`. Such a pair can be compared at equal sizes. The native sizes of a pair can differ.

-}
ecoOnlyWorkloads : List Workload
ecoOnlyWorkloads =
    [ Workload "flatarray-get-32" "array-get-32's reads on a FlatArray" FlatArrayRead.benchGet32 20000000 20000000 Nothing
    , Workload "flatarray-get-1k" "array-get-1k's reads on a FlatArray" FlatArrayRead.benchGet1k 20000000 20000000 Nothing
    , Workload "flatarray-get-1m" "array-get-1m's reads on a FlatArray" FlatArrayRead.benchGet1m 2000000 4000000 Nothing
    , Workload "flatarray-get-1m-float" "array-get-1m-float's reads on a FlatArray" FlatArrayRead.benchGet1mFloat 2000000 4000000 Nothing
    , Workload "flatarray-get-1m-boxed" "array-get-1m-boxed's reads on a FlatArray" FlatArrayRead.benchGet1mBoxed 2000000 4000000 Nothing
    , Workload "flatarray-get-seq-1m" "array-get-seq-1m's reads on a FlatArray" FlatArrayRead.benchGetSeq1m 10000000 20000000 Nothing
    , Workload "flatarray-bsearch-1m" "array-bsearch-1m's searches on a FlatArray" FlatArrayRead.benchBsearch1m 2000000 2000000 Nothing
    , Workload "flatarray-foldr-int" "array-foldr-int's work on a FlatArray" FlatArrayCallbacks.benchFoldrInt 400000 800000 Nothing
    , Workload "flatarray-foldl-float" "array-foldl-float's work on a FlatArray" FlatArrayCallbacks.benchFoldlFloat 3500000 2200000 Nothing
    , Workload "flatarray-foldl-boxed-acc" "array-foldl-boxed-acc's work on a FlatArray" FlatArrayCallbacks.benchFoldlBoxedAcc 1500000 2000000 Nothing
    , Workload "flatarray-map-string" "array-map-string's work on a FlatArray (append, not push)" FlatArrayCallbacks.benchMapString 1000000 900000 Nothing
    , Workload "flatarray-map-char" "array-map-char's work on a FlatArray (append, not push)" FlatArrayCallbacks.benchMapChar 800000 900000 Nothing
    , Workload "flatarray-map-captured" "array-map-captured's work on a FlatArray" FlatArrayCallbacks.benchMapCaptured 800000 600000 Nothing
    , Workload "flatarray-map-unknown" "array-map-unknown's work on a FlatArray" FlatArrayCallbacks.benchMapUnknown 1000000 700000 Nothing
    , Workload "seqdict-int" "SeqDict build and lookup of size Int keys (dict-int's work)" SeqDictKeys.benchInt 200000 200000 Nothing
    , Workload "seqdict-string" "the same with String keys (dict-string's)" SeqDictKeys.benchString 130000 250000 Nothing
    , Workload "seqdict-tuple" "the same with (Int, Int) keys (dict-tuple's)" SeqDictKeys.benchTuple 150000 300000 Nothing
    , Workload "seqdict-custom" "the same with Cell Int Int | Label String keys, which Dict cannot take" SeqDictKeys.benchCustom 150000 250000 Nothing
    , Workload "seqdict-churn" "size inserts into a sliding window of 1,024 keys, each with a remove and a get" SeqDictOps.benchChurn 300000 300000 Nothing
    , Workload "seqdict-update" "SeqDict.update counts of size keys from a range of size / 16" SeqDictOps.benchUpdate 300000 300000 Nothing
    , Workload "seqdict-iterate" "ten passes of foldl, foldr, toList, keys, values, map and filter over size entries" SeqDictOps.benchIterate 100000 100000 Nothing
    , Workload "seqdict-small" "size dicts of 1 to 8 entries, each built and probed" SeqDictOps.benchSmall 300000 300000 Nothing
    , Workload "seqdict-equality" "== and unorderedEquals, ten times, on dicts of size entries" SeqDictOps.benchEquality 100000 100000 Nothing
    , Workload "seqdict-algebra" "SeqDict union, intersect, diff and merge over size keys (dict-algebra's work)" SeqDictAlgebra.bench 56000 56000 Nothing
    , Workload "seqset-distinct" "SeqSet.fromList of size values, mostly duplicates (set-distinct's work)" SeqSetOps.benchDistinct 230000 230000 Nothing
    , Workload "seqset-algebra" "SeqSet union, intersect, diff and filter over size members (set-algebra's work)" SeqSetOps.benchAlgebra 70000 70000 Nothing
    , Workload "seqdict-union-small" "dict-union-small's work on SeqDict: small into large, insert-sized" SeqDictAlgebra.benchUnionSmall 200000 200000 Nothing
    , Workload "seqset-union-small" "the same on SeqSet" SeqSetOps.benchUnionSmall 200000 200000 Nothing
    , Workload "seqdict-longkey" "dict-longkey's work on SeqDict String: every key hashed in full" SeqLargeKeys.benchLongKey 40000 40000 Nothing
    , Workload "ja-roundtrip" "size iterations of: Json.Auto.encode the 20,000 rows (a view), decode it at its own type (constant time), compare the head" JsonAutoBench.roundTrip 1000000 1000000 Nothing
    , Workload "ja-encode-text" "Json.Encode.encode the 20,000 rows' Json.Auto view, size times" JsonAutoBench.encodeText 18 18 Nothing
    , Workload "ja-encode-handwritten" "the same rows with a handwritten encoder (ja-encode-text's work), size times" JsonAutoBench.encodeHandwritten 18 18 Nothing
    , Workload "ja-decode-text" "decode the rows' text with Json.Auto.decoder (jr-rows-decode's work), size times" JsonAutoBench.decodeText 18 18 Nothing
    , Workload "ja-decode-handwritten" "decode the rows' Json.Auto view with list (map5 ...) (jr-rows-decode-value's work), size times" JsonAutoBench.decodeHandwritten 18 18 Nothing
    , Workload "seqdict-longkey-reuse" "size long key Strings built once, then looked up four times over" SeqLargeKeys.benchLongKeyReuse 40000 40000 Nothing
    , Workload "seqdict-intern" "intern-cached-hash's work with a SeqDict keyed by the type trees" SeqLargeKeys.benchIntern 40000 40000 Nothing
    , Workload "seqdict-prefixkey" "size 2,000-character keys sharing all but their last 6, built once, looked up four times over" SeqLargeKeys.benchPrefixKey 20000 65000 Nothing
    , Workload "seqdict-prefixkey-fresh" "the same, each lookup key freshly built" SeqLargeKeys.benchPrefixKeyFresh 20000 31000 Nothing
    , Workload "seqdict-collide" "size 4,200-character keys differing only after unit 4,096, past a prefix-only String hash" SeqLargeKeys.benchCollide 1500 19000 Nothing
    , Workload "seqdict-multi-lookup" "size type-tree keys, each looked up in three dicts and then got-or-inserted: one key, several operations per function" SeqLargeKeys.benchMultiLookup 40000 40000 Nothing
    , Workload "seqdict-built-keys" "size keys built as prefix ++ middle ++ code from long parts that are keys themselves, each lookup building its key again" SeqLargeKeys.benchBuiltKeys 20000 43000 Nothing
    , Workload "kv-int" "seqdict-int's work on Kv, the unordered hash trie" KvOps.benchInt 200000 360000 Nothing
    , Workload "kv-string" "seqdict-string's work on Kv" KvOps.benchString 130000 270000 Nothing
    , Workload "kv-tuple" "seqdict-tuple's work on Kv" KvOps.benchTuple 150000 340000 Nothing
    , Workload "kv-custom" "seqdict-custom's work on Kv" KvOps.benchCustom 150000 260000 Nothing
    , Workload "kv-churn" "seqdict-churn's sliding window on Kv" KvOps.benchChurn 300000 620000 Nothing
    , Workload "kv-update" "seqdict-update's counts with Kv.update" KvOps.benchUpdate 300000 460000 Nothing
    , Workload "kv-intern" "seqdict-intern's hash-consing of type trees with a Kv Ty Ty" KvOps.benchIntern 40000 40000 Nothing
    , Workload "kv-map-fold" "Kv.map and Kv.foldUnordered over a Kv Int Int of size entries, ten passes" KvOps.benchMapFold 170000 170000 Nothing
    , Workload "hashcons-plain" "size type terms hash-consed twice through a SeqDict PTy PTy table: every lookup hashes the node's whole subtree" HashCons.benchHashConsPlain 100000 100000 Nothing
    , Workload "hashcons-hashed" "the same terms with Hashed children and HashedSet.intern: every node hashes from its children's stored hashes" HashCons.benchHashConsHashed 100000 100000 Nothing
    , Workload "seqdict-structkeys" "size keys (List Int, String) with 50-element lists in a SeqDict, each looked up 20 times: every lookup hashes the list" HashCons.benchStructKeysPlain 20000 20000 Nothing
    , Workload "hasheddict-structkeys" "the same keys made Hashed once in a HashedDict, every lookup probing with the same Hashed objects" HashCons.benchStructKeysHashed 20000 75000 Nothing
    , Workload "traverse-plain" "a balanced tree of 2^14 leaves built once, its leaves summed size times" HashCons.benchTraversePlain 200 2700 Nothing
    , Workload "traverse-hashed" "the same tree with Hashed children, each reached through Hash.value" HashCons.benchTraverseHashed 200 2100 Nothing
    , Workload "hashed-build" "a tree of 2^12 leaves built size times through a recursive builder whose children are hashed (builder ...), each summed" HashCons.benchBuildHashed 200 2500 Nothing
    , Workload "hashed-spine" "size values hashed (case ... of ...), two branches of three building a constructor, summed through Hash.value" HashCons.benchSpineHashed 1000000 2600000 Nothing
    , Workload "seqset-prefixkey-rounds" "size 500-character keys sharing all but their last 6 in a SeqSet, member-tested 32 times over" SeqLargeKeys.benchSetPrefixRounds 15000 39000 Nothing
    ]



-- OPTIONS


{-| What the command line asks for.

`warmup` and `runs` are the numbers of untimed and timed runs of each workload. `list` takes
precedence over `print`, and with neither the workloads are timed.

`selected` holds the workloads named, each with the size to run it at, in the order given. When it is
empty all the workloads are timed, but `print` needs at least one.

-}
type alias Options =
    { warmup : Int
    , runs : Int
    , list : Bool
    , print : Bool
    , json : Bool
    , nativeSizes : Bool
    , selected : List ( Workload, Int )
    }


{-| Returns `options` updated from the arguments `args`, or a message about the first argument that
is wrong.

`options.nativeSizes` must already be right, because a workload named without a size gets its default
size as it is read. An option that needs a number and is the last argument is reported as unknown.

-}
parseArgs : List String -> Options -> Result String Options
parseArgs args options =
    case args of
        [] ->
            Ok options

        "--list" :: rest ->
            parseArgs rest { options | list = True }

        "--print" :: rest ->
            parseArgs rest { options | print = True }

        "--json" :: rest ->
            parseArgs rest { options | json = True }

        "--native-sizes" :: rest ->
            -- Already set by `main`, before any workload is selected, so it applies wherever it is.
            parseArgs rest { options | nativeSizes = True }

        "--warmup" :: n :: rest ->
            count "--warmup" 0 n |> Result.andThen (\w -> parseArgs rest { options | warmup = w })

        "--runs" :: n :: rest ->
            count "--runs" 1 n |> Result.andThen (\r -> parseArgs rest { options | runs = r })

        arg :: rest ->
            if String.startsWith "-" arg then
                Err ("unknown option " ++ arg)

            else
                selection options arg |> Result.andThen (\s -> parseArgs rest { options | selected = options.selected ++ [ s ] })


{-| Reads an argument of the form `NAME` or `NAME=SIZE` and returns the workload with the size to run
it at, or a message if there is no such workload or the size is not a whole number of at least 1.
Capital letters in the name are accepted. A bare `NAME` gets the size `defaultSize` returns.
-}
selection : Options -> String -> Result String ( Workload, Int )
selection options arg =
    let
        ( name, size ) =
            case String.split "=" arg of
                [ n, s ] ->
                    ( n, Just s )

                _ ->
                    ( arg, Nothing )
    in
    case List.filter (\w -> w.name == String.toLower name) workloads of
        w :: _ ->
            case size of
                Nothing ->
                    Ok ( w, defaultSize options w )

                Just s ->
                    count name 1 s |> Result.map (\n -> ( w, n ))

        [] ->
            Err ("unknown workload " ++ name ++ " (see --list)")


{-| Returns the size a workload runs at when none is given: its native size if `nativeSizes` is set,
and its JavaScript size otherwise.
-}
defaultSize : Options -> Workload -> Int
defaultSize options w =
    if options.nativeSizes then
        w.nativeSize

    else
        w.size


{-| Reads `s` as an Int that must be at least `least`. The message for any other text names the
option or workload `what` that the number was for.
-}
count : String -> Int -> String -> Result String Int
count what least s =
    case String.toInt s of
        Just n ->
            if n >= least then
                Ok n

            else
                Err (what ++ " must be at least " ++ String.fromInt least)

        Nothing ->
            Err (what ++ " needs a number, not " ++ s)



-- TIMING


{-| Runs a workload once between two clock reads, and gives the elapsed milliseconds and whether its
check passed.
-}
timeOnce : (Int -> Bool) -> Int -> Task x ( Int, Bool )
timeOnce bench size =
    Time.now
        |> Task.andThen
            (\start ->
                let
                    ok =
                        bench size

                    -- Branching on the result makes the second clock read wait for it.
                    stop =
                        if ok then
                            Time.now

                        else
                            Task.map identity Time.now
                in
                stop |> Task.map (\end -> ( Time.posixToMillis end - Time.posixToMillis start, ok ))
            )


{-| What the timed runs of one workload gave. The times are in milliseconds.

`ok` is `True` if every timed run passed its check. `times` holds the time of each timed run, in the
order they ran.

-}
type alias Measurement =
    { ok : Bool
    , median : Float
    , mean : Float
    , fastest : Int
    , times : List Int
    }


{-| Runs a workload at the given size, first `options.warmup` times untimed and then `options.runs`
times timed, and gives the figures of the timed runs. A check that fails in a warm-up run is not
reported.
-}
measure : Options -> Workload -> Int -> Task x Measurement
measure options w size =
    Task.sequence (List.repeat options.warmup (timeOnce w.bench size))
        |> Task.andThen (\_ -> Task.sequence (List.repeat options.runs (timeOnce w.bench size)))
        |> Task.map
            (\samples ->
                let
                    inOrder =
                        List.map Tuple.first samples

                    times =
                        List.sort inOrder
                in
                { ok = List.all Tuple.second samples
                , median = median times
                , mean = toFloat (List.sum inOrder) / toFloat (max 1 (List.length inOrder))
                , fastest = List.head times |> Maybe.withDefault 0
                , times = inOrder
                }
            )


{-| Returns the median of a list of numbers in ascending order. For an even count it is the mean of
the middle two.
-}
median : List Int -> Float
median sorted =
    let
        n =
            List.length sorted

        at i =
            List.drop i sorted |> List.head |> Maybe.withDefault 0 |> toFloat
    in
    if modBy 2 n == 1 then
        at (n // 2)

    else
        (at (n // 2 - 1) + at (n // 2)) / 2



-- OUTPUT


{-| Returns one line of the results table, without a newline, from the texts of its six columns. A
text shorter than its column is padded with spaces, and a longer one pushes the rest of the line to
the right.
-}
row : String -> String -> String -> String -> String -> String -> String
row name size check med fastest mean =
    String.padRight 17 ' ' name
        ++ String.padLeft 9 ' ' size
        ++ String.padLeft 7 ' ' check
        ++ String.padLeft 11 ' ' med
        ++ String.padLeft 9 ' ' fastest
        ++ String.padLeft 11 ' ' mean


{-| The result of timing one workload, with the size it ran at.
-}
type alias Outcome =
    { workload : Workload
    , size : Int
    , measurement : Measurement
    }


{-| Times one workload at the given size and gives the result. Without `options.json` it also prints
the workload's row of the table.
-}
runOne : System.Environment -> Options -> ( Workload, Int ) -> Task x Outcome
runOne env options ( w, size ) =
    measure options w size
        |> Task.andThen
            (\m ->
                let
                    outcome =
                        Outcome w size m
                in
                if options.json then
                    Task.succeed outcome

                else
                    Stream.logLine (row w.name (String.fromInt size) (checkText m.ok) (String.fromFloat m.median) (String.fromInt m.fastest) (String.fromFloat (toFloat (round (m.mean * 10)) / 10))) env.stdout
                        |> Task.map (\_ -> outcome)
            )


{-| Returns the word printed for a check that passed or failed.
-}
checkText : Bool -> String
checkText ok =
    if ok then
        "ok"

    else
        "WRONG"


{-| Returns the results as JSON text: an object with the numbers of warm-up and timed runs, and a
list of the workloads with their figures. The keys that hold times end in `Ms`, for milliseconds.
-}
encodeOutcomes : Options -> List Outcome -> String
encodeOutcomes options outcomes =
    let
        encodeOutcome o =
            Encode.object
                [ ( "name", Encode.string o.workload.name )
                , ( "size", Encode.int o.size )
                , ( "ok", Encode.bool o.measurement.ok )
                , ( "medianMs", Encode.float o.measurement.median )
                , ( "fastestMs", Encode.int o.measurement.fastest )
                , ( "meanMs", Encode.float o.measurement.mean )
                , ( "timesMs", Encode.list Encode.int o.measurement.times )
                ]
    in
    Encode.encode 2
        (Encode.object
            [ ( "warmup", Encode.int options.warmup )
            , ( "runs", Encode.int options.runs )
            , ( "workloads", Encode.list encodeOutcome outcomes )
            ]
        )


{-| Times the selected workloads one after another, or all of them if none is selected, and prints
the results to standard output.

The table is printed a row at a time, as each workload finishes, and the JSON text once at the end. If
a timed run failed its check, it prints the number of workloads with a wrong result to standard error
and sets the exit code to 1.

-}
runAll : System.Environment -> Options -> Task x ()
runAll env options =
    let
        chosen =
            if List.isEmpty options.selected then
                List.map (\w -> ( w, defaultSize options w )) workloads

            else
                options.selected

        step one doneSoFar =
            doneSoFar |> Task.andThen (\done -> runOne env options one |> Task.map (\o -> o :: done))

        header =
            if options.json then
                Task.succeed ()

            else
                Stream.logLine ("warmup " ++ String.fromInt options.warmup ++ ", runs " ++ String.fromInt options.runs ++ "; times in ms, lower is better\n") env.stdout
                    |> Task.andThen (\_ -> Stream.logLine (row "workload" "size" "check" "median" "fastest" "mean") env.stdout)
    in
    header
        |> Task.andThen (\_ -> List.foldl step (Task.succeed []) chosen)
        |> Task.map List.reverse
        |> Task.andThen
            (\outcomes ->
                let
                    wrong =
                        List.length (List.filter (\o -> not o.measurement.ok) outcomes)

                    report =
                        if options.json then
                            Stream.logLine (encodeOutcomes options outcomes) env.stdout

                        else
                            Task.succeed ()
                in
                report
                    |> Task.andThen
                        (\_ ->
                            if wrong > 0 then
                                Stream.logLine (String.fromInt wrong ++ " workload(s) gave a wrong result") env.stderr
                                    |> Task.andThen (\_ -> System.setExitCode 1)

                            else
                                Task.succeed ()
                        )
            )


{-| Prints all the workloads, whichever are selected, with both default sizes and what each one does.

The output is a line of text for each, or with `options.json` a JSON object. The JSON also says which
workloads are eco-only (`ecoOnly`).

-}
listWorkloads : System.Environment -> Options -> Task x ()
listWorkloads env options =
    if options.json then
        Encode.object
            [ ( "workloads"
              , Encode.list
                    (\w ->
                        Encode.object
                            [ ( "name", Encode.string w.name )
                            , ( "size", Encode.int w.size )
                            , ( "nativeSize", Encode.int w.nativeSize )
                            , ( "about", Encode.string w.about )
                            , ( "ecoOnly", Encode.bool (List.member w.name (List.map .name ecoOnlyWorkloads)) )
                            ]
                    )
                    workloads
              )
            ]
            |> Encode.encode 2
            |> (\json -> Stream.logLine json env.stdout)

    else
        workloads
            |> List.map (\w -> String.padRight 17 ' ' w.name ++ String.padLeft 9 ' ' (String.fromInt w.size) ++ String.padLeft 9 ' ' (String.fromInt w.nativeSize) ++ "  " ++ w.about)
            |> String.join "\n"
            |> (\listing -> Stream.logLine listing env.stdout)



{-| Prints the standard text output of each selected workload at its size. A workload that has none is
run once, and the result of its check is printed.

With no workload selected it prints a message to standard error and sets the exit code to 2. A check
that fails leaves the exit code as it is.

-}
printOutputs : System.Environment -> Options -> Task x ()
printOutputs env options =
    case options.selected of
        [] ->
            Stream.logLine "bench: --print needs a workload" env.stderr
                |> Task.andThen (\_ -> System.setExitCode 2)

        selected ->
            selected
                |> List.map
                    (\( w, size ) ->
                        case w.output of
                            Just output ->
                                Stream.logString (output size) env.stdout

                            Nothing ->
                                Stream.logLine (checkText (w.bench size)) env.stdout
                    )
                |> Task.sequence
                |> Task.map (\_ -> ())



-- MAIN


{-| The program. It lists the workloads, prints their outputs or times them, as the arguments ask. For
arguments it cannot read it prints a message to standard error and sets the exit code to 2.

Without options there are 3 warm-up runs and 11 timed ones. `--native-sizes` is looked for before the
arguments are read in order, so that it applies to workloads named before it too.

-}
main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            case parseArgs (List.drop 1 env.args) (Options 3 11 False False False (List.member "--native-sizes" (List.drop 1 env.args)) []) of
                Ok options ->
                    if options.list then
                        listWorkloads env options

                    else if options.print then
                        printOutputs env options

                    else
                        runAll env options

                Err problem ->
                    Stream.logLine ("bench: " ++ problem) env.stderr
                        |> Task.andThen (\_ -> System.setExitCode 2)
        )
