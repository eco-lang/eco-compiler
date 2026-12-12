#!/usr/bin/env python3
"""Creates the X7c edit copies /tmp/x7k/x7c/edits/eN from the pristine copy edits/base.
e1, e7: X1's diffs apply as-is; the others are hand-ported to current master (same intent)."""
import os, re, shutil, subprocess, sys
E = '/tmp/x7k/x7c/edits'
BASE = E + '/base'
X12 = '/work/design_docs/incremental-builds/experiments/x12/edit-diffs'

def fresh(e):
    d = os.path.join(E, e)
    if os.path.exists(d):
        shutil.rmtree(d)
    shutil.copytree(BASE, d, symlinks=True)
    return d

def sub(d, rel, old, new, count=1):
    p = os.path.join(d, rel)
    s = open(p).read()
    n = s.count(old)
    assert n >= 1, (rel, old[:80])
    if count == 1:
        assert n == 1, (rel, n, old[:80])
    s = s.replace(old, new, 1)
    open(p, 'w').write(s)

def patch(e):
    d = fresh(e)
    subprocess.run(['patch', '-p5', '-s', '-i', f'{X12}/{e}.diff'], cwd=d, check=True)

# e1 string literal in leaf CAF Terminal.Main.outro ; e7 crash message in Prelude.head
patch('e1'); patch('e7')

# e2 new case branch in Intrinsics.stringIntrinsic
d = fresh('e2')
sub(d, 'Compiler/IR/Kernel/Intrinsics.elm',
    '''        ( "length", [ ( a, Mono.MString ) ] ) ->
            Just (StringLength a)
''', '''        ( "length", [ ( a, Mono.MString ) ] ) ->
            Just (StringLength a)

        ( "length", [ ( _, Mono.MChar ) ] ) ->
            Nothing
''')

# e3 new Dict String <new type> CAF + Dict.get at that new type in charIntrinsic
d = fresh('e3')
sub(d, 'Compiler/IR/Kernel/Intrinsics.elm',
    '''        ( "toLower", [ ( a, Mono.MChar ) ] ) ->
            Just (CharCase { upper = False } a)

        _ ->
            Nothing
''', '''        ( "toLower", [ ( a, Mono.MChar ) ] ) ->
            Just (CharCase { upper = False } a)

        ( _, [ ( a, _ ) ] ) ->
            case Dict.get name charIntrinsicAliases of
                Just AliasToCode ->
                    Just (CharToInt a)

                Just AliasFromCode ->
                    Just (CharFromInt a)

                Nothing ->
                    Nothing

        _ ->
            Nothing


type CharAlias
    = AliasToCode
    | AliasFromCode


charIntrinsicAliases : Dict.Dict String CharAlias
charIntrinsicAliases =
    Dict.fromList [ ( "toCodeUnchecked", AliasToCode ), ( "fromCodeUnchecked", AliasFromCode ) ]
''')
sub(d, 'Compiler/IR/Kernel/Intrinsics.elm', 'import Compiler.IR.Mono.Abi as MonoAbi\n', 'import Compiler.IR.Mono.Abi as MonoAbi\nimport Dict\n')

# e4 new field in record alias Ctx.FuncSignature (all construction sites)
d = fresh('e4')
p = os.path.join(d, 'Compiler/GenerateMlir/Context.elm')
s = open(p).read()
s = s.replace('''    , evaluatorBoxesAll : Bool
    }''', '''    , evaluatorBoxesAll : Bool
    , sigVersion : Int
    }''', 1)
s, n = re.subn(r'(\n( *), evaluatorBoxesAll = (True|False)\n)', lambda m: m.group(1) + m.group(2) + ', sigVersion = 0\n', s)
print('e4 construction sites', n)
open(p, 'w').write(s)

# e5 rename parameter argTypes->argTys in Intrinsics.kernelIntrinsic
d = fresh('e5')
sub(d, 'Compiler/IR/Kernel/Intrinsics.elm',
    '''kernelIntrinsic home name argTypes resultType =
    kernelIntrinsicOn home name (List.map (\\ty -> ( ty, ty )) argTypes) resultType''',
    '''kernelIntrinsic home name argTys resultType =
    kernelIntrinsicOn home name (List.map (\\ty -> ( ty, ty )) argTys) resultType''')

# e6 unused top-level fn with a lambda in Compiler.Core.Name (was Compiler.Data.Name)
d = fresh('e6')
p = os.path.join(d, 'Compiler/Core/Name.elm')
s = open(p).read()
i = [m.start() for m in re.finditer(r'\n\n\n', s)]
# insert after the import block: before the first top-level comment/definition after the last import
last_imp = s.index('\n-}\n') + 3
s = s[:last_imp] + '\n\n\n{-| Unused helper (x12 edit e6). -}\nsuffixAll : List String -> List String\nsuffixAll names =\n    List.map (\\n -> n ++ "_") names\n' + s[last_imp:]
open(p, 'w').write(s)

# e8 new top-level fn isTruthy in Builder.Eco.Config, called from one site
d = fresh('e8')
sub(d, 'Builder/Eco/Config.elm', '''    if List.member t [ "1", "true", "yes", "on" ] then
        Just True''', '''    if isTruthy t then
        Just True''')
p = os.path.join(d, 'Builder/Eco/Config.elm')
open(p, 'a').write('\n\n{-| Whether an environment flag value reads as "on". -}\nisTruthy : String -> Bool\nisTruthy t =\n    List.member t [ "1", "true", "yes", "on" ]\n')

# e9 comment-only edit near the top of GenerateMlir.Expr
d = fresh('e9')
sub(d, 'Compiler/GenerateMlir/Expr.elm', '\nimport Array exposing (Array)\n',
    '\n-- x12 e9: a comment-only edit.\n-- It shifts every region below by two lines.\n\nimport Array exposing (Array)\n')

# e10 extra String.replace in the small, widely used Names.canonicalToMLIRName
d = fresh('e10')
sub(d, 'Compiler/GenerateMlir/Names.elm', '''    moduleName
        |> String.replace "." "_"
''', '''    moduleName
        |> String.replace "." "_"
        |> String.replace "-" "_"
''')

# e11 an importer (Compiler.Docs) constructs the function-carrying RResult (home
#     Compiler.Reporting.Result) with a NEW lambda
d = fresh('e11')
sub(d, 'Compiler/Docs.elm', '''onlyInExports name (A.At region _) =
    ReportingResult.throw (E.NameOnlyInExports name region)''', '''onlyInExports name (A.At region _) =
    ReportingResult.RResult (\\info warnings -> ReportingResult.RErr info warnings (OneOrMore.one (E.NameOnlyInExports name region)))''')

# e12 remove such a construction: Pattern.verifyWithIds via verify + map instead of its own RResult lambda
d = fresh('e12')
p = os.path.join(d, 'Compiler/Canonicalize/Pattern.elm')
s = open(p).read()
start = s.index('verifyWithIds context (ReportingResult.RResult k) =')
end = s.index('\n\n\n', start)
s = s[:start] + '''verifyWithIds context computation =
    ReportingResult.map (\\( ( value, idState ), dict ) -> ( value, dict, idState )) (verify context computation)''' + s[end:]
open(p, 'w').write(s)

# e13 a new lambda inside a polymorphic container (Maybe, from elm/core) built in Terminal.Make,
#     destructured in Maybe and folded in Builder.Eco.Config
d = fresh('e13')
sub(d, 'Terminal/Make.elm', '''                                            if on then
                                                setting.parse "1"

                                            else
                                                Nothing''', '''                                            if on then
                                                setting.parse "1"

                                            else
                                                Just (\\c -> c)''')

# e14 an importer passes a NEW error-building lambda into the function field of
#     Compiler.Lexer.Primitives.Eerr/Cerr (the most-settled ctor rows)
d = fresh('e14')
sub(d, 'Compiler/Parse/Variable.elm', '''                P.Eerr st.row st.col toError
''', '''                P.Eerr st.row st.col (\\r c -> toError r c)
''', count=0)
