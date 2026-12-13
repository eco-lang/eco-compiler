#!/usr/bin/env python3
"""Run the start-up benchmark: for each N and variant, R runs of a fresh JVM; report median process
wall time, in-process ms for creating+calling all N closures once, loaded class count.
Modes: plain (default CDS of the JDK), appcds (dynamic AppCDS archive made by a training run),
aot (JDK 25+ AOT cache, -XX:AOTCacheOutput one-step training; archives classes, linked lambda call sites).
usage: run.py JAVA WORKDIR R N... """
import subprocess, sys, time, statistics, os, re
java, W, R = sys.argv[1], sys.argv[2], int(sys.argv[3]); Ns = sys.argv[4:]
names = {'D': 'direct (no closure)', 'A': 'AOT class per target', 'I': 'indy/LambdaMetafactory', 'M': 'Eco today (ldc MH + Object[])'}
def run(cmd):
    t = time.perf_counter(); o = subprocess.run(cmd, capture_output=True, text=True); e = time.perf_counter() - t
    if o.returncode: print(o.stderr[-2000:]); raise SystemExit(1)
    m = re.search(r'ms=([\d.]+) classes=(\d+)', o.stdout); return e * 1000, float(m.group(1)), int(m.group(2))
print('| N | variant | mode | wall ms (median) | in-main ms | classes loaded |'); print('|---|---|---|---|---|---|')
for N in Ns:
    d = f'{W}/n{N}'
    for v in 'DMAI':
        jar = f'{d}/{v}.jar'; main = f'b.Main{v}'
        for mode in ('plain', 'appcds', 'aot'):
            extra = []
            if mode == 'appcds':
                arc = f'{d}/{v}.jsa'
                if os.path.exists(arc): os.remove(arc)
                run([java, f'-XX:ArchiveClassesAtExit={arc}', '-Xlog:cds=off', '-cp', jar, main]); extra = [f'-XX:SharedArchiveFile={arc}', '-Xlog:cds=off']
            if mode == 'aot':
                arc = f'{d}/{v}.aot'
                if os.path.exists(arc): os.remove(arc)
                run([java, f'-XX:AOTCacheOutput={arc}', '-Xlog:aot=off', '-Xlog:cds=off', '-cp', jar, main]); extra = [f'-XX:AOTCache={arc}', '-Xlog:aot=off', '-Xlog:cds=off']
            rs = [run([java] + extra + ['-cp', jar, main]) for _ in range(R)]
            print(f'| {N} | {names[v]} | {mode} | {statistics.median(r[0] for r in rs):.0f} | {statistics.median(r[1] for r in rs):.1f} | {rs[0][2]} |', flush=True)
