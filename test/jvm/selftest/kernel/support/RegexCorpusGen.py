#!/usr/bin/env python3
"""Regenerates RegexCorpus.java, the native results the JVM regex engine is checked against.

The cases below are run through the vendored SRELL exactly as the native kernel runs it
(RegexOracle.cpp, compiled here against elm-kernel/vendor/srell.hpp), and a selection of them
(at most two subjects per pattern and flags; long subjects pinned by digest) is written as the
corpus RegexTest checks. Usage, from the repo root:

    python3 test/jvm/selftest/kernel/support/RegexCorpusGen.py

Needs a C++20 compiler (c++). The output is deterministic.
"""
import hashlib, os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.environ.get('ECO_REPO') or os.path.normpath(os.path.join(HERE, '..', '..', '..', '..'))

# ----------------------------------------------------------------------------------------------
# Differential corpus: (flags, pattern, subject). flags: '' | 'i' | 'm' | 'im'.
C = []
def add(p, subjects, flags=('',)):
    for f in flags:
        for s in subjects:
            C.append((f, p, s))

TXT = ['', 'a', 'abc', 'aaa', 'abcabc', 'xAbCx', 'hello world', 'foo bar  baz', '123 abc 456',
       'a\nb\nc', 'line1\r\nline2', 'ab cd', 'é É e E', '\U0001F600x\U0001F601', '\ud800lone\udc00',
       'Straße STRASSE', 'ſ s S K k K', 'ΣΑΣ σας ς', 'tab\there', 'a.b*c+d?e', '(x)[y]{z}', 'a-b_c']

# literals, escapes, classes
for p in [r'a', r'abc', r'b', r'c', r'xyz', r'\.', r'\*', r'\+', r'\?', r'\(', r'\)', r'\[', r'\]', r'\{', r'\}',
          r'\|', r'\/', r'\^', r'\$', r'\\', r'\t', r'\n', r'\r', r'\v', r'\f', r'\0', r'\x41', r'\x61', r'A',
          r'\u{41}', r'\u{1F600}', r'😀', r'\uD83D', r'\cJ', r'\cj', r'.', r'..', r'\d', r'\D', r'\w', r'\W',
          r'\s', r'\S', r'\b', r'\B', r'[abc]', r'[^abc]', r'[a-c]', r'[a-]', r'[-a]', r'[\d-]', r'[\w.]', r'[^\s]',
          r'[\b]', r'[\-]', r'[]', r'[^]', r'[A-Z]', r'[\x00-\x7F]+', r'[^\x00-\x7F]', r'[\uD800-\uDFFF]',
          r'[😀]', r'[é]', r'[\s\S]', r'[\d\D]', r'\p{L}', r'\p{Lu}', r'\P{L}', r'\p{Script=Greek}', r'\p{sc=Latn}',
          r'\p{scx=Grek}', r'\p{Nd}+', r'\p{ASCII}', r'\p{Any}', r'\p{Assigned}', r'\p{General_Category=Letter}',
          r'[\p{L}\d]+', r'[^\p{L}]', r'\p{Lowercase}', r'\p{Alphabetic}', r'\p{White_Space}', r'\p{Emoji}']:
    add(p, TXT[:12] + TXT[12:], ('', 'i'))

# anchors, multiline
for p in [r'^', r'$', r'^a', r'a$', r'^$', r'^abc$', r'^\w+', r'\w+$', r'(?:^|,)x', r'^.*$', r'\bb', r'b\b', r'\Bb', r'^(?=a)']:
    add(p, ['a', 'abc', 'a\nb', 'ab\nab', '\n', '', 'x,x', 'line1\r\nline2', 'ab ab', 'b b'], ('', 'm', 'im'))

# quantifiers greedy/lazy
for p in [r'a*', r'a+', r'a?', r'a*?', r'a+?', r'a??', r'a{2}', r'a{2,}', r'a{2,3}', r'a{0,2}', r'a{1,3}?', r'a{3,5}',
          r'a{7,}', r'a{0}', r'a{1}', r'a{,3}', r'a{2,1}', r'(ab)*', r'(ab)+?', r'(?:ab){2}', r'(a|b)*c', r'(a|ab)(c|bcd)(d*)',
          r'[ab]{2,5}?b', r'.*a', r'.*?a', r'(.*)(\d+)', r'(.*?)(\d+)', r'x*y*z*', r'(a*)*', r'(a*)+', r'(a|)+', r'(?:a?)*b',
          r'a{10,20}', r'\d{3,}', r'(a{2}){2}', r'(?:a+){2,3}b', r'([ab]+){3,}', r'(a?){5}a{5}']:
    add(p, ['', 'a', 'aa', 'aaa', 'aaaa', 'aaaaaaa', 'aaaaaaaaaaaaaaaaaaaaaaaaa', 'ab', 'abab', 'ababab', 'abcd', 'b',
            'aabaab', 'xyzzy', 'abc123def4567', 'aaaaa', 'bbabaabbbab'], ('', 'i'))

# groups, captures, alternation, backrefs, named
for p in [r'(a)(b)?(c)', r'(a)|(b)', r'(a)|b', r'((a)|(b))+', r'(a(b(c)))', r'(?:(a)|b)*', r'(\w)\1', r'(\w)\1+',
          r'(a)\1', r'\1(a)', r'(a)\2(b)', r'(a)?\1b', r'(?<x>.)\k<x>', r'(?<first>\w+)\s(?<last>\w+)', r'(?<a>x)|(?<a>y)',
          r'(?<a>x)(?<a>y)', r'\k<nope>(?<x>a)', r'(?i:a)b', r'(?i)ab', r'(?m)^b', r'(?s).', r'(?-i:a)', r'(?i-m:a)',
          r'a(?i)b', r'(?ii:a)', r'(?x:a)', r'(?:)', r'()', r'(|a)', r'(a|)', r'a||b', r'|', r'(?:a|b|c)+', r'(abc|abd|ab)',
          r'(mm2|m|mm)', r'(foo|foobar)', r'(a)(?:b)(c)', r'((((((((((a))))))))))\10', r'(a)\11',
          r'([a-z])([a-z])\2\1', r'(?<n>a)\k<n>', r'(\d+)-\1', r'(?:(\w)(\w)?)+', r'(a)|(b)|(c)|(d)', r'(\w+?)(\d*)$']:
    add(p, ['abc', 'ac', 'ba', 'aabb', 'abab', 'abba', 'xx yy', 'John Smith', 'xy', 'AbAB', 'aA', 'a\nb', 'mm2 m mm',
            'foobarbaz foobaz', 'aaaaaaaaaaa', '12-12 3-4', 'abcd', 'zz'], ('', 'i'))

# lookarounds
for p in [r'a(?=b)', r'a(?!b)', r'(?<=a)b', r'(?<!a)b', r'(?<=a+)b', r'(?<=(a+))b', r'(?<=\d{2})x', r'(?<=^|,)\w+',
          r'(?=(\w+))', r'(?!a)\w', r'(?=a)*', r'(?<=a)', r'(?<!^)x', r'\w+(?=,)', r'(?<=(?<=a)b)c', r'(?=(a))\1b',
          r'(?<=([ab])+)c', r'(?<=\1(a))b', r'(?<!\w)\w', r'x(?=y|z)', r'(?<=ab|b)c', r'(?<=a.*)b', r'(?<=^a.*)b']:
    add(p, ['ab', 'ac', 'bab', 'aab', 'cab', 'xab,c', 'a,b,c', '12x3x45x', 'aaaab', 'abc', 'abcabc', 'xy xz xx',
            'aac abc bbc', 'abb', 'aaa'], ('', 'i', 'm'))

# case folding specifics
for p in [r'k', r'K', r's', r'S', r'K', r'ſ', r'ss', r'ß', r'σ', r'Σ', r'ς', r'é', r'É', r'[a-z]+', r'[A-Z]+',
          r'[k]', r'[^k]', r'\w', r'\W', r'\bk\b', r'(k)\1', r'[Ā-ſ]+', r'[α-ω]+', r'ǆ', r'Ǆ', r'ǅ', r'i', r'I',
          r'İ', r'ı', r'[i-k]', r'[K]', r'\p{Lu}', r'[^\p{Lu}]', r'Ⓐ', r'ⓐ', r'\u{10400}', r'[ŉ]']:
    add(p, ['kKK', 'sSſ', 'ßẞss', 'σςΣ', 'éÉ', 'ǄǅǆDž', 'iIİı', 'Ⓐⓐ', 'Straße', 'İstanbul', 'KKk', 'ŉ'], ('', 'i'))

# errors / syntax corner cases (most should be compile errors)
for p in [r'(', r')', r'[', r']', r'{', r'}', r'a{', r'a{1', r'a{1,', r'a{1,2', r'*', r'+', r'?', r'a**', r'a+*', r'a?+',
          r'\\', '\\', r'\c', r'\c1', r'\x', r'\x1', r'\xZZ', r'\u', r'\u12', r'\u{', r'\u{110000}', r'\u{}', r'\p', r'\p{',
          r'\p{Foo}', r'\p{L', r'\p{sc=Foo}', r'\p{RGI_Emoji}', r'\q', r'\a', r'\e', r'\-', r'\_', r'\ ', r'\8', r'\9', r'\00',
          r'\01', r'[z-a]', r'[\d-z]', r'[a-\d]', r'(?', r'(?<', r'(?<a', r'(?<1a>x)', r'(?<a>', r'(?=a)+', r'(?!a)*',
          r'(?<=a)?', r'(?P<a>x)', r'(?#c)', r'x{2}{3}', r'^*', r'$+', r'\b+', r'(?i)(?m)a', r'(?-)', r'(?i-i:a)', r'(?v)[a]',
          r'(?y)a', r'(?n)(a)', r'(?s:.)', r'(?is:a.)', r'[[a]]', r'[a&&b]', r'[a--b]', r'a{4294967295}', r'a{4294967296}',
          r'a{99999999999}', r'(?<a>.)(?<a>.)', r'\k<a>', r'(?<a>.)\k<b>', r'(?<π>x)', r'(?<a>x)\k<a>', r'(?<a😀>x)',
          r'((((((((((((((((((((((((((((((((((((((((((((((((((a))))))))))))))))))))))))))))))))))))))))))))))))))']:
    add(p, ['a', 'aa', 'abc', '{', '}', ']', 'a{1', '\\', 'aaaa', 'xx'], ('',))

# budget / pathological
add(r'(a+)+b', ['a' * n for n in (5, 12, 18, 19, 20, 21, 25)] + ['a' * 25 + 'b', 'a' * 30 + 'c'])
add(r',|(a+)+b', ['x,' * 50 + 'a' * 30])
add(r'(a|a)+$', ['a' * n + 'b' for n in (10, 20, 22, 24)])
add(r'(x+x+)+y', ['x' * n for n in (10, 15, 20, 25)])
add(r'(\w+\s?)+$', ['word ' * 6 + '!', 'word ' * 12 + '!'])
add(r'^(a*)*$', ['a' * 20 + 'b', 'a' * 30 + 'b'])
add(r'(.*a){12}', ['a' * 11 + 'b' * 5, 'a' * 20])
add(r'(?:a|b|ab)*c', ['ab' * 15, 'ab' * 15 + 'c'])
# long subjects (no stack overflow)
add(r'a*', ['a' * 100000])
add(r'(a)*', ['a' * 50000])
add(r'(?:ab)+', ['ab' * 50000])
add(r'.*x', ['y' * 3000 + 'x'])
add(r'\s+', [' a' * 20000])
add(r'(a|b)*c', ['ab' * 20000 + 'c'])
add(r'[^,]+', ['field,' * 5000])
add(r'x', ['abc' * 10000 + 'x'])

# compiler's own patterns
# The compiler's own unescape pattern (Shader.elm): \\n|\\"|\\'|\\\\ as the regex text.
add('\\\\n|\\\\"|\\\\\'|\\\\\\\\', ['a\\nb\\"c\\\\d\\\'e', '\\\\n', 'no escapes', '\\q\\n'])
add(r'^\s*', ['   abc', '', 'abc', '\t\n x'])
add(r'^\s+', ['   abc', '', 'abc'])
add(r'^-?(?:0|[1-9]\d*)', ['-120x', '0', '007', 'x1'])
add(r'^-?(?:0|[1-9]\d*)\.\d+', ['-1.5x', '0.25', '1.', '.5'])
add(r'^([A-Za-z0-9\/+]{4})*([A-Za-z0-9\/+]{2}[A-Za-z0-9\/+=]{2})?$', ['SGVsbG8=', 'SGVsbG8', 'SGVsbA==', '', 'a!b=', 'QUJD' * 50])

# empty-match iteration and surrogates
for p in [r'', r'\b', r'(?=a)', r'a*?', r'(?:)', r'$', r'^', r'x*', r'.', r'[^a]', r'\B', r'(?=.)', r'(?<=.)']:
    add(p, ['', 'a', 'ab', 'aaa', '\U0001F600', 'a\U0001F600b', '\udc00\ud800', 'bab'], ('', 'm'))


# v-mode (enabled by a leading (?v)), sticky (?y), nosubs (?n), dotall (?s)
V = []
for p in [r'(?v)[a]', r'(?v)[\w--\d]+', r'(?v)[\w&&[a-f]]+', r'(?v)[[a-c][x-z]]+', r'(?v)[\q{abc|d}]', r'(?v)[\q{abc|ab|}]x',
          r'(?v)\p{RGI_Emoji}', r'(?v)[\p{RGI_Emoji}--\q{\u{1F600}}]', r'(?v)[^\q{ab}]', r'(?v)[a&&&b]', r'(?v)[a-z--[aeiou]]+',
          r'(?v)[\p{L}--\p{Ll}]+', r'(?v)[(]', r'(?v)[\(]', r'(?v)[a--]', r'(?v)[&&a]', r'(?v)[a&&]', r'(?vi)[\q{ABC}]',
          r'(?v)(?i:[\q{abc}k])', r'(?y)a', r'(?y)b', r'(?n)(a)(b)', r'(?n)(?<x>a)\k<x>', r'(?s).+', r'(?s-i:.)', r'(?vm)^[\q{ab}]$',
          r'(?v)[\q{}]', r'(?v)[\q{a}]+', r'(?v)\P{RGI_Emoji}', r'(?v)[\p{Basic_Emoji}]', r'(?v)[[^a]&&[a-c]]', r'(?v)[\d\q{x|yz}]+']:
    V += [('', p, s) for s in ['abc', 'abcd ab', 'xyz', 'ABC aBc', '\U0001F600\U0001F601', 'kKK', 'a\nb', 'ba', '(a', 'hello WORLD', '12yz3x']]
    V += [('i', p, s) for s in ['ABC aBc', 'kKK']]
C += V

# Left out: (?:foo|foobar)baz and its kind, which the native compiler never finishes compiling
# (SRELL 4.140's reorder_piece leaves an uninitialised state, srell.hpp:20128-20183); RegexTest
# pins the JVM's defined behaviour for it instead.
CASES = C

def hx(s):
    b = s.encode('utf-16-le', 'surrogatepass')
    return ''.join('%04x' % (b[i] | b[i + 1] << 8) for i in range(0, len(b), 2))

def runs(s):
    """A long subject as '~' and runs 'count*hexblock' joined by '.': each run the block (1-8 units)
    repeated count times, chosen greedily to cover the most units."""
    out, i = [], 0
    while i < len(s):
        best = (1, 1)
        for per in range(1, 9):
            block = s[i:i + per]
            if len(block) < per:
                break
            n = 1
            while s[i + n * per:i + (n + 1) * per] == block:
                n += 1
            if n * per > best[0] * best[1]:
                best = (n, per)
        n, per = best
        out.append('%d*%s' % (n, hx(s[i:i + per])))
        i += n * per
    return '~' + '.'.join(out)

def main():
    tmp = tempfile.mkdtemp(prefix='regex-oracle-')
    exe = os.path.join(tmp, 'oracle')
    subprocess.run(['c++', '-O2', '-std=c++20', '-I', os.path.join(REPO, 'elm-kernel', 'vendor'),
                    '-o', exe, os.path.join(HERE, 'RegexOracle.cpp')], check=True)
    lines = ['%s\t%s\t%s' % (f or '-', hx(p), hx(s)) for f, p, s in CASES]
    out = subprocess.run([exe], input='\n'.join(lines) + '\n', capture_output=True, text=True,
                         check=True).stdout.splitlines()
    assert len(out) == len(lines)
    rows, seen = [], {}
    for (f, p, s), line, want in zip(CASES, lines, out):
        key = (f, p)
        n = seen.get(key, 0)
        if len(s) > 200:
            rows.append('%s\t%s\t%s\t#%s' % (f or '-', hx(p), runs(s), hashlib.sha256(want.encode()).hexdigest()[:32]))
        elif n < 2:
            seen[key] = n + 1
            rows.append(line + '\t' + want)
    text = '\n'.join(rows) + '\n'
    parts = [text[k:k + 60000] for k in range(0, len(text), 60000)]
    def lit(t):
        return '"' + t.replace('\\', '\\\\').replace('"', '\\"').replace('\n', '\\n') + '"'
    consts = []
    for i, part in enumerate(parts):
        chunks = [part[k:k + 96] for k in range(0, len(part), 96)]
        consts.append('    private static final String PART_%d =\n            %s;\n' % (
            i, '\n            + '.join(lit(c) for c in chunks)))
    src = (
        '// GENERATED by test/jvm/selftest/kernel/support/RegexCorpusGen.py from the native engine\n'
        '// (elm-kernel/vendor/srell.hpp run as RegexExports.cpp runs it). Do not edit.\n'
        'package kernel.support;\n\n'
        '/**\n'
        ' * The native regex results RegexTest checks the JVM engine against: one row per case,\n'
        ' * {@code flags TAB pattern TAB subject TAB result}, pattern and subject as 4 hex digits per\n'
        ' * UTF-16 unit (a long subject as {@code ~} and runs {@code count*hexblock} joined by\n'
        ' * {@code .}). The result is RegexOracle.cpp\'s line ({@code C<code>}, or {@code M} and the\n'
        ' * matches, then {@code E<code>} if iterating threw), or {@code #} and the first 32 hex\n'
        ' * digits of its SHA-256 for a long subject. %d rows.\n'
        ' */\n'
        'public final class RegexCorpus {\n'
        '    private RegexCorpus() {}\n\n'
        + ''.join(consts) +
        '\n    /** The rows, in order. */\n'
        '    public static String[] rows() {\n'
        '        return String.join("", %s).split("\\n");\n'
        '    }\n'
        '}\n') % (len(rows), ', '.join('PART_%d' % i for i in range(len(parts))))
    open(os.path.join(HERE, 'RegexCorpus.java'), 'w').write(src)
    print('%d cases, %d rows' % (len(CASES), len(rows)))

if __name__ == '__main__':
    main()
