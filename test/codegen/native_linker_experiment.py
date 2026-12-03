#!/usr/bin/env python3
"""Measure actual Linux output links without changing the compiler's defaults."""
import argparse
import csv
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import statistics
import sys
import time


def spawn(command, log, env=None, stdin=None):
    started = time.monotonic()
    with open(log, 'wb') as output, open(stdin or os.devnull, 'rb') as source:
        actions = [(os.POSIX_SPAWN_DUP2, output.fileno(), 1),
                   (os.POSIX_SPAWN_DUP2, output.fileno(), 2),
                   (os.POSIX_SPAWN_DUP2, source.fileno(), 0)]
        pid = os.posix_spawn(command[0], command, env or os.environ.copy(), file_actions=actions)
        _, status = os.waitpid(pid, 0)
    return os.waitstatus_to_exitcode(status), time.monotonic() - started


def must(command, log, env=None, stdin=None):
    status, elapsed = spawn(command, log, env, stdin)
    if status:
        raise RuntimeError(f'{log}: exit {status}: {shlex.join(command)}')
    return elapsed


def capture_link(boot, obj, output, evidence, config, gc=False):
    log = evidence / (output.name + '-capture.log')
    command = [str(boot), str(obj), '-o', str(output), '--verbose', '--lowering-stats=false']
    if gc:
        command.append('--gc-sections')
    must(command, log)
    lines = [line.split('link (direct ld):', 1)[1] for line in log.read_text().splitlines()
             if '[eco-native] link (direct ld):' in line]
    if len(lines) != 1:
        raise RuntimeError(f'Missing exact link command: {log}')
    args = shlex.split(lines[0])
    # The driver deletes its temporary scripts after linking. Recreate the
    # exact script contents its source specifies, using configured basenames.
    for index, arg in enumerate(args[:-1]):
        if arg != '-T':
            continue
        old = args[index + 1]
        path = evidence / (output.name + '-' + str(index) + '.ld')
        if 'keep-stackmaps' in old:
            text = 'SECTIONS { .llvm_stackmaps : { KEEP(*(.llvm_stackmaps)) } } INSERT AFTER .rodata;\n'
        elif 'runtime-text' in old:
            names = re.findall(r'"(lib(?:EcoEntryStatic|EcoRuntimeStatic|ElmKernel_[^"/]+|EcoKernel_[^"/]+)\.a)"', config)
            names = list(dict.fromkeys(names))
            text = 'SECTIONS { .text.eco_runtime : {' + ''.join(' *' + name + ':*(.text .text.*)' for name in names) + ' } } INSERT BEFORE .text;\n'
        else:
            raise RuntimeError('Unknown deleted linker script: ' + old)
        path.write_text(text)
        args[index + 1] = str(path)
    (evidence / (output.name + '-argv.json')).write_text(json.dumps(args, indent=2) + '\n')
    return args


def inspect(binary, prefix):
    for option, suffix in [('-hW', 'header'), ('-SW', 'sections'), ('-lW', 'segments'), ('-dW', 'dynamic')]:
        must([shutil.which('readelf'), option, str(binary)], Path(str(prefix) + '-' + suffix + '.txt'))
    header = Path(str(prefix) + '-header.txt').read_text()
    sections = Path(str(prefix) + '-sections.txt').read_text()
    stackmaps = [line for line in sections.splitlines() if '.llvm_stackmaps' in line]
    dynamic = Path(str(prefix) + '-dynamic.txt').read_text()
    return {'elf_dyn': bool(re.search(r'Type:\s+DYN', header)),
            'textrel': 'TEXTREL' in dynamic,
            'stackmaps_allocated': bool(stackmaps and re.search(r'\sA\S*\s', stackmaps[0]))}


def main(args):
    boot = args.boot.resolve(strict=True)
    root = args.source_root.resolve(strict=True)
    evidence = args.evidence.resolve()
    evidence.mkdir(parents=True, exist_ok=True)
    config = (boot.parent / 'include/eco/EcoBootConfig.h').read_text()
    env = os.environ.copy()
    env['ECO_OBJ_CACHE'] = '0'
    fixtures = [('hello', args.hello.resolve(strict=True)),
                ('app', args.app.resolve(strict=True)),
                ('self', args.self_input.resolve(strict=True)),
                ('moving-roots', root / 'test/codegen/hashed_view_slot.mlir'),
                ('tagged-roots', root / 'test/codegen/tagged_words.mlir')]
    for source in args.gc_input:
        source = source.resolve(strict=True)
        fixtures.append((source.stem, source))
    linkers = [('bfd', shutil.which('ld.bfd'), [], False),
               ('lld-notext', shutil.which('ld.lld'), ['-z', 'notext'], False),
               ('lld-plain-rejection', shutil.which('ld.lld'), [], False),
               ('mold-script-rejection', shutil.which('mold'), ['-z', 'notext'], False)]
    (evidence / 'availability.json').write_text(json.dumps(linkers, indent=2) + '\n')
    for name, path, _, _ in linkers:
        if path:
            must([path, '--version'], evidence / (name + '-version.txt'))
    rows = []
    failures = []
    for label, source in fixtures:
        expected_source = root / 'test/eco-kernel/src' / (label + '.elm')
        if not expected_source.exists():
            expected_source = source
        obj = evidence / (label + '.o')
        object_command = [str(boot), str(source), '--emit=obj', '-o', str(obj), '-O', '0',
                          '--parallel-opt=dev', '--lowering-stats=false']
        try:
            must(object_command, evidence / (label + '-object.log'), env)
        except RuntimeError as error:
            failures.append(str(error))
            continue
        profiles = [('exe', '', False)]
        if label not in ('app', 'self'):
            profiles.append(('gc-exe', '', True))
        if label == 'hello':
            profiles += [('shared', '.so', False), ('node', '.node', False)]
        for profile, suffix, gc in profiles:
            stem = label + '-' + profile
            output = evidence / (stem + '-capture' + suffix)
            try:
                template = capture_link(boot, obj, output, evidence, config, gc)
            except RuntimeError as error:
                failures.append(str(error))
                continue
            for name, linker, extra_flags, drop_layout in linkers:
                rejection_probe = name.endswith('rejection')
                if not linker or (rejection_probe and (label != 'hello' or profile != 'exe')):
                    continue
                times = []
                final = evidence / (stem + '-' + name + suffix)
                status = 0
                repetitions = args.repetitions if label in ('app', 'self') else 1
                for repetition in range(repetitions):
                    command = [linker, *extra_flags, *template[1:]]
                    if drop_layout:
                        for index in range(len(command) - 2, 0, -1):
                            if command[index] == '-T' and '.text.eco_runtime' in Path(command[index + 1]).read_text():
                                del command[index:index + 2]
                    command[command.index('-o') + 1] = str(final)
                    if repetition == 0:
                        (evidence / (stem + '-' + name + '-command.json')).write_text(json.dumps(command, indent=2) + '\n')
                    status, elapsed = spawn(command, evidence / (stem + '-' + name + f'-link-{repetition}.log'))
                    if status:
                        break
                    times.append(elapsed)
                row = {'fixture': label, 'profile': profile, 'linker': name, 'status': status, 'times_s': times}
                if times:
                    row.update(min_s=min(times), median_s=statistics.median(times))
                if status == 0:
                    row.update(inspect(final, evidence / (stem + '-' + name)))
                    if not row['elf_dyn'] or not row['stackmaps_allocated']:
                        failures.append(stem + '/' + name + ': ELF/stackmap contract failed')
                    if profile in ('exe', 'gc-exe') and label != 'app':
                        guest_env = env.copy()
                        guest_env['ECO_GC_EXIT_MAJOR'] = '1'
                        events = evidence / (stem + '-' + name + '-gc.tsv')
                        guest_env['ECO_GC_EVENT_LOG'] = str(events)
                        log = evidence / (stem + '-' + name + '-run.log')
                        guest_command = [str(final), '--version'] if label == 'self' else [str(final)]
                        run_status, _ = spawn(guest_command, log, guest_env)
                        text = log.read_text()
                        expected = (['Hello World!'] if label == 'hello' else
                                    ['0.2.0'] if label == 'self' else
                                    re.findall(r'(?:\/\/|--) CHECK: (.*)', expected_source.read_text()))
                        cursor = 0
                        matches = True
                        for expected_line in expected:
                            found = text.find(expected_line, cursor)
                            if found < 0:
                                matches = False
                                break
                            cursor = found + len(expected_line)
                        row.update(run_status=run_status, output_ok=matches)
                        if run_status or not row['output_ok']:
                            failures.append(stem + '/' + name + ': guest failed')
                        if label not in ('hello', 'self'):
                            collections = []
                            if events.exists():
                                with events.open() as event_file:
                                    collections = list(csv.DictReader(event_file, delimiter='\t'))
                            minors = [event for event in collections if event.get('kind') == 'minor']
                            row['minor_collections'] = len(minors)
                            row['matched_stack_frames'] = sum(int(event.get('frames_matched', 0)) for event in minors)
                            row['scanned_stack_slots'] = sum(int(event.get('stack_slots', 0)) for event in minors)
                            if not minors or not row['matched_stack_frames'] or not row['scanned_stack_slots']:
                                failures.append(stem + '/' + name + ': no observed live stack-root scanning')
                    elif label == 'hello' and profile in ('shared', 'node'):
                        if profile == 'shared':
                            expression = ('import ctypes,sys; x=ctypes.CDLL(sys.argv[1]); '
                                          'x.eco_app_start.argtypes=[ctypes.c_int,ctypes.c_void_p,ctypes.c_char_p]; '
                                          'assert x.eco_app_start(0,None,None)==0; '
                                          'x.eco_app_stop(); assert x.eco_app_join()==0; print("EMBED_STOPPED")')
                            command = [sys.executable, '-c', expression, str(final)]
                            expected = 'EMBED_STOPPED'
                        else:
                            expression = ('const x=require(process.argv[1]); const m=Object.values(x.Elm)[0]; '
                                          'const app=m.init(); app.stop().then(()=>console.log("NODE_STOPPED"));')
                            command = [shutil.which('node'), '-e', expression, str(final)]
                            expected = 'NODE_STOPPED'
                        log = evidence / (stem + '-' + name + '-run.log')
                        run_status, _ = spawn(command, log, env)
                        row.update(run_status=run_status, output_ok=expected in log.read_text())
                        if run_status or not row['output_ok']:
                            failures.append(stem + '/' + name + ': host lifecycle failed')
                elif not rejection_probe:
                    failures.append(stem + '/' + name + ': link failed')
                rows.append(row)
                print(json.dumps(row), flush=True)
        (evidence / 'results.json').write_text(json.dumps({'results': rows, 'failures': failures}, indent=2) + '\n')
    if failures:
        raise SystemExit('\n'.join(failures))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--boot', type=Path, required=True)
    parser.add_argument('--source-root', type=Path, required=True)
    parser.add_argument('--hello', type=Path, required=True)
    parser.add_argument('--app', type=Path, required=True)
    parser.add_argument('--self', dest='self_input', type=Path, required=True)
    parser.add_argument('--evidence', type=Path, required=True)
    parser.add_argument('--gc-input', type=Path, action='append', default=[])
    parser.add_argument('--repetitions', type=int, default=5)
    main(parser.parse_args())
