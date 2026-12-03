#!/usr/bin/env python3
"""Measure actual Linux output links without changing the compiler's defaults."""
import argparse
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
            names = re.findall(r'"(lib(?:EcoEntryStatic|EcoRuntimeStatic|ElmKernel_[^"/]+|EcoKernel_[^"/]+|EcoSystem_[^"/]+)\.a)"', config)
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
    return {'elf_dyn': bool(re.search(r'Type:\s+DYN', header)),
            'stackmaps_allocated': bool(stackmaps and re.search(r'\sA\S*\s', stackmaps[0]))}


def main(args):
    boot = args.boot.resolve(strict=True)
    root = args.source_root.resolve(strict=True)
    evidence = args.evidence.resolve()
    evidence.mkdir(parents=True, exist_ok=True)
    config = (boot.parent / 'include/eco/EcoBootConfig.h').read_text()
    env = os.environ.copy()
    env['ECO_OBJ_CACHE'] = '0'
    fixtures = [('hello', args.hello.resolve(strict=True)), ('app', args.app.resolve(strict=True)),
                ('order', root / 'test/codegen/order_from_sign.mlir')]
    linkers = [(name, shutil.which(name)) for name in ('ld.bfd', 'ld.lld', 'mold')]
    (evidence / 'availability.json').write_text(json.dumps(linkers, indent=2) + '\n')
    for name, path in linkers:
        if path:
            must([path, '--version'], evidence / (name + '-version.txt'))
    rows = []
    failures = []
    for label, source in fixtures:
        obj = evidence / (label + '.o')
        must([str(boot), str(source), '--emit=obj', '-o', str(obj), '-O', '0',
              '--parallel-opt=dev', '--lowering-stats=false'], evidence / (label + '-object.log'), env)
        for profile, suffix, gc in [('exe', '', False), ('gc-exe', '', True), ('shared', '.so', False), ('node', '.node', False)]:
            stem = label + '-' + profile
            output = evidence / (stem + '-capture' + suffix)
            try:
                template = capture_link(boot, obj, output, evidence, config, gc)
            except RuntimeError as error:
                failures.append(str(error))
                continue
            for name, linker in linkers:
                if not linker:
                    continue
                times = []
                final = evidence / (stem + '-' + name + suffix)
                status = 0
                for repetition in range(args.repetitions):
                    command = [linker, *template[1:]]
                    command[command.index('-o') + 1] = str(final)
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
                    if profile in ('exe', 'gc-exe') and label in ('hello', 'order'):
                        guest_env = env.copy()
                        guest_env['ECO_GC_EXIT_MAJOR'] = '1'
                        log = evidence / (stem + '-' + name + '-run.log')
                        run_status, _ = spawn([str(final)], log, guest_env)
                        text = log.read_text()
                        expected = (['Hello World!'] if label == 'hello' else
                                    re.findall(r'// CHECK: (.*)', source.read_text()))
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
                else:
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
    parser.add_argument('--evidence', type=Path, required=True)
    parser.add_argument('--repetitions', type=int, default=5)
    main(parser.parse_args())
