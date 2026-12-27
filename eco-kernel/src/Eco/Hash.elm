module Eco.Hash exposing (stringWithSeed, string, string64, bytes128, executableHash)

{-| Lets a program stand a short number or name in for a string or a block of
bytes, computed by a loop in the kernel rather than element by element in Elm.

Different inputs can have the same hash, so equal hashes do not prove that the
inputs are equal.

The kernel is native code, Java or JavaScript, depending on what the program was
compiled to, and that decides which hashes may be stored or compared between
programs. The _narrow_ string hash, `stringWithSeed`, and the hash of bytes,
`bytes128`, are the same on all three. The _wide_ string hash, `string64`, is
not. Both string hashes read the whole string, as UTF-16 code units.

@docs stringWithSeed, string, string64, bytes128, executableHash

-}

import Bytes exposing (Bytes)
import Eco.Kernel.Hash


{-| Returns the narrow hash of `s`, starting from `seed`. The result is in
`[0, 2^26)` for every seed, negative ones included, so two of them pack into one
Int as `a * 2^26 + b`, which JavaScript still holds exactly.

For the code units `c_i` of `s`, with `mod` as `modBy`, it is the last `h` of

    h_0     = seed mod 2^26
    h_(i+1) = (h_i * 33 + c_i + 7) mod 2^26

-}
stringWithSeed : Int -> String -> Int
stringWithSeed seed s =
    Eco.Kernel.Hash.stringWithSeed seed s


{-| Returns the narrow hash of `s`, as `stringWithSeed` does with the seed 23.
-}
string : String -> Int
string s =
    Eco.Kernel.Hash.stringWithSeed 23 s


{-| Returns the wide hash of `s`, starting from `seed`: an Int that may be
negative, of 64 bits natively and on the JVM, and between `-2^31` and `2^31`
under JavaScript.

Native code, the JVM and JavaScript each compute a different function, so the
result must not be stored or compared between them. It is also too wide to pack
with another hash into one Int; `stringWithSeed` is the one for that.

-}
string64 : Int -> String -> Int
string64 seed s =
    Eco.Kernel.Hash.string64 seed s


{-| Returns the 128-bit hash of all of `b`, as 32 lowercase hexadecimal digits.
It is MurmurHash3 (the `x86_128` variant) with seed 0, its four 32-bit parts
written 8 digits each. Native code, the JVM and JavaScript give the same digits.
-}
bytes128 : Bytes -> String
bytes128 b =
    Eco.Kernel.Hash.bytes128 b


{-| Identifies the build of the running executable, in hexadecimal digits: the
build id that the linker stored in it, or the `bytes128` hash of its file if it
has none. The two differ in length. Under `eco run` the executable is the one
that runs programs, whichever program that is.

It is the empty string when there is neither: always under JavaScript and on the
JVM, and natively when the file cannot be found or read. Two empty strings
therefore do not mean the same build.

-}
executableHash : String
executableHash =
    Eco.Kernel.Hash.executableHash
