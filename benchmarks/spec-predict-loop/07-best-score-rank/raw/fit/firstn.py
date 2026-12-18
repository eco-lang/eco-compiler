#!/usr/bin/env python3
"""firstn.py <label>=<ulog prefix> ...: ranking-quality view from unit logs. For each first call after main,
the speculative jobs started after it and before the next first call (in start order); of the first 1 / 3 / 10
of them, how many units were later first-called (spec column held/joined at their call). Also: speculative jobs
in total, later called, and first calls served by speculation (held or joined) vs on demand, and pauses."""
import csv, sys


def load(prefix):
    lines = [l for l in open(prefix + '.events.csv') if not l.startswith('#')]
    calls, specs = [], []
    for r in csv.DictReader(lines):
        t = r['trigger']
        if t.startswith('call:'):
            calls.append(r)
        elif t == 'spec' and r['start_s']:
            specs.append(r)
    return calls, specs


def main():
    print('| job | row | first calls | spec jobs / later called | first 1 / 3 / 10 jobs after a first call: later called | '
          'jobs in those windows | first calls held / joined / on demand | pauses s |')
    print('|---|---|---|---|---|---|---|---|')
    for arg in sys.argv[1:]:
        label, prefix = arg.split('=', 1)
        calls, specs = load(prefix)
        called = {int(c['unit']): float(c['request_s']) for c in calls}
        specs.sort(key=lambda r: float(r['start_s']))
        times = sorted(float(c['request_s']) for c in calls)
        hits = {1: 0, 3: 0, 10: 0}
        injobs = 0
        j = 0
        for i, t in enumerate(times):
            nxt = times[i + 1] if i + 1 < len(times) else float('inf')
            while j < len(specs) and float(specs[j]['start_s']) < t:
                j += 1
            k = j
            win = []
            while k < len(specs) and float(specs[k]['start_s']) < nxt:
                win.append(specs[k])
                k += 1
            injobs += len(win)
            for n in hits:
                hits[n] += sum(1 for s in win[:n] if called.get(int(s['unit']), -1) > float(s['start_s']))
        later = sum(1 for s in specs if called.get(int(s['unit']), -1) > float(s['start_s']))
        held = sum(1 for c in calls if c['spec'] == 'held')
        joined = sum(1 for c in calls if c['spec'] == 'joined')
        pauses = sum(float(c['released_s']) - float(c['request_s']) for c in calls if c['released_s'])
        print(f'| {label.split(":")[0]} | {label.split(":")[1]} | {len(calls)} | {len(specs)} / {later} | '
              f'{hits[1]} / {hits[3]} / {hits[10]} | {injobs} | {held} / {joined} / {len(calls) - held - joined} | {pauses:.2f} |')


main()
