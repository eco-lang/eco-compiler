#!/usr/bin/env python3
"""Focused stable string identities. Run through locked-build.sh --cmd.

Usage: python3 test/codegen/stable_string_symbols.py --ecoc PATH --output-dir PATH
An optional --baseline-ecoc proves that the former encounter-order naming fails
both insertion controls. --data-only tests a binary before slot metadata lands.
"""

import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess


def frame(value):
    if isinstance(value, bytes):
        return 'bytes:' + str(len(value)) + ':' + ''.join(f'{byte},' for byte in value)
    return 'unicode:' + str(len(value)) + ':' + ''.join(f'{ord(char)},' for char in value)


def symbol(kind, owner, value, ordinal):
    key = 'eco.string.site.v1:' + frame(kind) + frame(owner) + frame(value) + ':' + str(ordinal)
    return '__eco_str_' + hashlib.sha256(key.encode('ascii')).hexdigest()


def run(ecoc, source, output_dir, label, cache=False, serial=False, expected_failure=False):
    path = output_dir / (label + '.mlir')
    path.write_text(source)
    env = dict(os.environ, ECO_STRLIT_CACHE='1' if cache else '0',
               ECO_PREMAT_PARALLEL='0' if serial else '1',
               ECO_ECO2LLVM_PARALLEL='0' if serial else '1')
    result = subprocess.run([str(ecoc), str(path), '-emit=mlir-llvm'], env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (output_dir / (label + '.out')).write_text(result.stdout)
    if expected_failure:
        assert result.returncode != 0, f'{label}: occupied symbol was silently reused'
        assert 'stable string symbol already defined:' in result.stdout, result.stdout
    else:
        assert result.returncode == 0, f'{label}: ecoc failed, see {output_dir / (label + ".out")}'
    return result.stdout


def definitions(output):
    return dict(re.findall(r'llvm\.mlir\.global[^\n@]*@([^\s(]+)([^\n]*)', output))


def references(output, owner):
    body = output.split('llvm.func @' + owner + '(', 1)[1].split('\n  llvm.func ', 1)[0]
    return re.findall(r'llvm\.mlir\.addressof @(__eco_str_[0-9a-f]+)', body)


def require_metadata(header, name, source_owner):
    expected = {'eco.unit_id': 'eco.unit.v1:fixture', 'eco.owner': 'fixture.owner',
                'eco.module': 'Fixture', 'eco.package': 'test/identity',
                'eco.identity_version': '1', 'eco.symbol_id': name}
    if source_owner != 'stable_owner':
        expected = {'eco.unit_id': 'eco.unit.v1:link', 'eco.identity_version': '1',
                    'eco.module': '', 'eco.package': '', 'eco.symbol_id': name}
    for attr, value in expected.items():
        assert f'{attr} = "{value}"' in header, f'{name}: missing {attr}={value}'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--ecoc', type=Path, required=True)
    parser.add_argument('--baseline-ecoc', type=Path)
    parser.add_argument('--output-dir', type=Path, required=True)
    parser.add_argument('--data-only', action='store_true')
    args = parser.parse_args()
    args.ecoc = args.ecoc.resolve()
    args.output_dir.mkdir(parents=True, exist_ok=True)
    source = Path(__file__).with_suffix('.mlir').read_text()
    caf_source = Path(__file__).with_name('stable_caf_metadata.mlir').read_text()
    caf_output = run(args.ecoc, caf_source, args.output_dir, 'caf-metadata')
    caf_symbol = '__eco_caf$stable_fixture'
    require_metadata(definitions(caf_output)[caf_symbol], caf_symbol, 'stable_owner')
    print('PASS CAF slot ownership survives global lowering')
    earlier_owner = '''func.func @earlier_owner() -> !eco.value {
      %v = eco.string_literal "different-owner" : !eco.value
      return %v : !eco.value
    }'''
    earlier_literal = '''%inserted = eco.string_literal "different-content" : !eco.value
    eco.dbg %inserted : !eco.value'''
    earlier_case = '''%inserted = eco.case %s : !eco.value [0, 1] -> (i64)
        {case_kind = "str", string_patterns = ["different-pattern"]} {
      %v = arith.constant 6 : i64
      eco.yield %v : i64
    }, {
      %v = arith.constant 7 : i64
      eco.yield %v : i64
    }
    eco.dbg %inserted : i64'''
    earlier_pattern = source.replace('[0, 1, 2, 3, 4]', '[0, 1, 2, 3, 4, 5]').replace(
        'string_patterns = ["keep", "keep",', 'string_patterns = ["different-pattern", "keep", "keep",').replace(
        '      %v = arith.constant 1 : i64',
        '      %v = arith.constant 6 : i64\n      eco.yield %v : i64\n    }, {\n'
        '      %v = arith.constant 1 : i64')
    edits = {
        'earlier-owner': source.replace('// EARLIER_OWNER', earlier_owner),
        'same-owner-different-literal': source.replace('// EARLIER_LITERAL', earlier_literal),
        'same-owner-different-case': source.replace('// EARLIER_CASE', earlier_case),
        'same-case-different-pattern': earlier_pattern,
    }
    expected_literals = [symbol('literal', 'stable_owner', value, ordinal) for value, ordinal in
                         [('keep', 0), ('keep', 1), ('😀', 0), ('a\0b', 0), (b'\xff', 0)]]
    expected_cases = [symbol('pattern', 'stable_case', value, ordinal) for value, ordinal in
                      [('keep', 0), ('keep', 1), ('😀', 0)]]
    expected = expected_literals + expected_cases
    assert len(set(expected)) == 8, 'distinct sites must have distinct interning addresses'
    base = run(args.ecoc, source, args.output_dir, 'base')
    data = definitions(base)
    assert set(data) == set(expected), f'wrong string data symbols: {set(data) ^ set(expected)}'
    for name in expected:
        require_metadata(data[name], name, 'stable_owner' if name in expected_literals else 'stable_case')
    assert references(base, 'stable_owner') == expected_literals, 'literal addresses disagree with materialization'
    assert references(base, 'stable_case') == expected_cases, 'pattern addresses disagree with materialization'
    assert base.count('llvm.call @eco_alloc_string_literal_utf8(') == 5, 'ASCII allocation sites merged'
    assert base.count('llvm.call @eco_alloc_string_literal(') == 3, 'UTF-16 allocation sites merged'
    assert '!llvm.array<2 x i16>' in data[expected_literals[2]], 'astral scalar needs a surrogate pair'
    assert '!llvm.array<3 x i8>' in data[expected_literals[3]], 'embedded NUL lost'
    for label, edited in edits.items():
        output = run(args.ecoc, edited, args.output_dir, label)
        unchanged = expected
        assert set(unchanged) <= set(definitions(output)), f'{label}: unrelated insertion renamed data'
        print(f'PASS {label}: unaffected literal and pattern names retained')
    serial = run(args.ecoc, source, args.output_dir, 'serial', serial=True)
    assert base == serial, 'serial and parallel pre-materialization/body conversion disagree'
    print('PASS canonical Unicode/byte keys, distinct same-content sites, references, allocations, metadata, serial=parallel')
    if not args.data_only:
        cached = run(args.ecoc, source, args.output_dir, 'cached', cache=True)
        cached_data = definitions(cached)
        for name in expected:
            slot = '__eco_strlit$' + name
            assert slot in cached_data, f'missing per-site mutable literal slot {slot}'
            require_metadata(cached_data[slot], slot, 'stable_owner' if name in expected_literals else 'stable_case')
        assert len(cached_data) == 2 * len(expected), 'literal slots or data were merged'
        print('PASS per-site mutable cache slots preserve source ownership and their own symbol IDs')
    occupied = source.replace('// EARLIER_OWNER',
        f'llvm.mlir.global internal constant @{expected_literals[0]}("poison") : !llvm.array<6 x i8>')
    run(args.ecoc, occupied, args.output_dir, 'occupied-data', expected_failure=True)
    occupied_function = source.replace('// EARLIER_OWNER', f'func.func private @{expected_literals[0]}()')
    run(args.ecoc, occupied_function, args.output_dir, 'occupied-function', expected_failure=True)
    print('PASS occupied data/function symbols rejected')
    identity_fixture = Path(__file__).with_name('stable_string_site_identity.mlir')
    case_fixture = Path(__file__).with_name('case_string_two_alt_jit.mlir')
    for fixture, expected_debug in ((identity_fixture, ['1', '1']),
                                     (case_fixture, ['1', '2', '3', '10', '20'])):
        for cache in ('0', '1'):
            label = fixture.stem + '-cache-' + cache
            env = dict(os.environ, ECO_STRLIT_CACHE=cache)
            result = subprocess.run([str(args.ecoc), str(fixture), '-emit=jit'], env=env,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            (args.output_dir / (label + '.out')).write_text(result.stdout)
            assert result.returncode == 0, f'{label}: JIT failed, see saved output'
            debug = re.findall(r'\[eco\.dbg\] (\d+)', result.stdout)
            assert debug == expected_debug, f'{label}: expected {expected_debug}, got {debug}'
            print(f'PASS {label}: runtime identity and case behavior unchanged')
    if args.baseline_ecoc:
        baseline = run(args.baseline_ecoc.resolve(), source, args.output_dir, 'old-base')
        for label in ('earlier-owner', 'same-owner-different-literal'):
            changed = run(args.baseline_ecoc.resolve(), edits[label], args.output_dir, 'old-' + label)
            before = references(baseline, 'stable_owner')
            after = references(changed, 'stable_owner')
            if label == 'same-owner-different-literal':
                after = after[1:]  # Compare original sites, not the added site.
            assert before != after, f'negative control {label} unexpectedly retained names'
            print(f'PASS negative control {label}: old encounter-order symbols shift')


if __name__ == '__main__':
    main()
