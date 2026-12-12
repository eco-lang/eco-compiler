#!/usr/bin/env python3
"""
Parameter sweeps of eco's String heap-config settings over the String benchmark pass.

The four settings (`docs/options.md`, "strings / ropes") are read at run time from the heap config
JSON that `ECO_HEAP_CONFIG` names, so one native build of `examples/benchmarks` serves every
variant: the binary is built once (and again only when the runtime archives, the benchmark sources
or the Stage 1 compiler are newer than it), and each variant is a heap config. Variants therefore
differ only in the setting, not in code layout.

Commands:
  sweep PARAM [PARAM ...]   one cell per value of each PARAM (the default ranges below, or
                            --values), others at their defaults, plus default-config controls
  combine                   the cartesian product of the best --top values per parameter, read
                            from earlier sweep folders (--from), or of an explicit --grid
  report DIR                rewrite DIR/report.md from DIR/runs_raw.tsv
  build                     only (re)build the benchmark binary

Each cell runs every workload of the pass in a process of its own (as `run.mjs` does), with
`--warmup`/`--runs` iterations, under GNU `time` for the peak RSS. Cells are run `--repeat` times,
the order rotated each repetition, with a control (the default config) every `--control-every`
cells, so drift over a long sweep shows up in the controls. A cell is valid only if every workload
passed its own result check.

Scores (report.md, summary.tsv), per cell, against the median of all control runs:
  gm_all     geometric mean over the pass of cell median / control median (below 1 is faster)
  gm_direct  the same over the workloads the String changes reach directly
  worst      the largest single ratio, and its workload
  gm_rss     the geometric mean ratio of peak RSS

Results go to <results_root>/<machine>/<timestamp>__<label>/, the root and machine coming from
heap-profile.local.json, as for heap-profile.py, whose TSV, folder and resume helpers this script
reuses. A folder is resumable with --resume-dir: cells already in runs_raw.tsv are skipped.
"""

import argparse
import importlib.util
import itertools
import json
import math
import os
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
BENCH_DIR = REPO / "examples/benchmarks"
BENCH_BIN = BENCH_DIR / "build/bench-sweep"
STAGE1 = REPO / "compiler/bin/index.js"
ECO_BOOT_NATIVE = REPO / "build/runtime/src/codegen/eco-boot-native"
SYSTEM_PACKAGE = REPO / "system-kernel-cpp"

# heap-profile.py's helpers: TSV writing, results folders, local config, medians.
_spec = importlib.util.spec_from_file_location("heap_profile", REPO / "heap-profile.py")
hp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(hp)

# ---------------------------------------------------------------------------
# The pass and the parameters
# ---------------------------------------------------------------------------

# Reached directly by the String operations the settings govern (append, slices, ropes,
# UTF-8 views, mixed-form comparison).
DIRECT = [
    "string-eq-mixed", "string-html-scan", "string-search-rope-tiny-leaves",
    "string-slice-walk", "string-append", "string-search-split-rope",
    "string-search-indexes-rope", "string-search-contains-rope", "string-search-affix-rope",
]

# Possibly reached: other String searches (their haystacks are built by appends), parsers,
# String-keyed containers, Json and Bytes text.
INDIRECT = [
    "string-search-split-flat", "string-search-split-utf8", "string-search-indexes-flat",
    "string-search-indexes-utf8", "string-search-contains-flat", "string-search-contains-utf8",
    "string-search-affix-flat", "string-search-affix-utf8",
    "lexer", "expr-parser", "json-parser", "csv-parser", "sexpr", "csv-split", "word-freq",
    "unicode-string", "string-join", "string-concat", "string-callbacks", "string-eq-same",
    "string-eq-prefix", "string-compare-prefix", "dc-string-map-filter", "dc-sortby-string",
    "dict-string", "seqdict-string", "kv-string",
    "json", "json-shapes", "json-decoders", "json-dict", "json-encode",
    "bytes-dynamic", "dc-regex-replace",
]

# Extra workloads that decode text from Bytes, for utf8_view_min_len (--set utf8).
UTF8_EXTRA = ["utf8-bytes", "decoded-snapshot", "binary-format", "bytes-u8-rows"]

SETS = {
    "string": DIRECT + INDIRECT,
    "direct": DIRECT,
    "utf8": DIRECT + INDIRECT + UTF8_EXTRA,
}

# Default sweep ranges. Values are what goes in the JSON (the byte-size parser reads "16K" as
# 16,384; these settings count UTF-16 units, not bytes). The default is marked in DEFAULTS.
RANGES = {
    # Total length up to which ++, concat and join copy into one leaf.
    "string_flatten_limit": ["8K", "16K", "32K", "64K", "128K", "256K", "512K", "1M"],
    # Operand length from which ++ builds a rope; "1G" is off (the behaviour before
    # plans/string-native-slow-cases.md: a rope only above string_flatten_limit).
    "string_append_rope_min": ["1K", "2K", "4K", "8K", "16K", "32K", "64K", "1G"],
    # Longest slice copied rather than viewed (0: every non-empty slice is a view).
    "string_tiny_slice_limit": [0, 16, 32, 64, 128, 256, 512, 1024],
    # Shortest ASCII run decoded from Bytes that becomes a zero-copy view (0: always a view).
    "utf8_view_min_len": [0, 8, 16, 32, 64, 128, 256, 1024],
}
DEFAULTS = {
    "string_flatten_limit": "128K",
    "string_append_rope_min": "16K",
    "string_tiny_slice_limit": 128,
    "utf8_view_min_len": 32,
}

RAW_COLUMNS = ["cell", "rep", "workload", "size", "median_ms", "ok", "peak_kib", "rc"]
SUMMARY_COLUMNS = ["cell", "config", "valid", "runs", "gm_all", "gm_direct", "worst",
                   "worst_workload", "gm_rss"]

CONTROL = "control"

# Workloads whose control median is below this many ms are left out of the scores (shown in the
# table only): with the 1 ms timer resolution, a 1-2 ms workload's ratio jumps between 0.5 and 2.
MIN_SCORED_MS = 5


def cell_name(cfg: dict) -> str:
    return CONTROL if not cfg else ",".join(f"{k}={cfg[k]}" for k in sorted(cfg))


def parse_value(v: str):
    return int(v) if v.isdigit() else v


# ---------------------------------------------------------------------------
# Build
# ---------------------------------------------------------------------------

def _newest(paths) -> float:
    newest = 0.0
    for p in paths:
        if p.is_file():
            newest = max(newest, p.stat().st_mtime)
    return newest


def binary_is_fresh() -> bool:
    if not BENCH_BIN.exists():
        return False
    inputs = max(
        hp._newest_archive_mtime(REPO / "build"),
        _newest((BENCH_DIR / "src").glob("*.elm")),
        _newest(SYSTEM_PACKAGE.rglob("*.elm")),
        _newest([STAGE1, ECO_BOOT_NATIVE]),
    )
    return BENCH_BIN.stat().st_mtime >= inputs


def build(force: bool) -> None:
    if not force and binary_is_fresh():
        print(f"benchmark binary up to date: {BENCH_BIN.relative_to(REPO)}")
        return
    print("building the native benchmark binary ...", flush=True)
    BENCH_BIN.parent.mkdir(parents=True, exist_ok=True)
    mlir = BENCH_BIN.with_suffix(".mlir")
    subprocess.run(["node", "--stack-size=65536", "--max-old-space-size=12288", str(STAGE1),
                    "make", "src/Bench.elm", "--optimize", f"--output={mlir}",
                    f"--local-package=eco/system={SYSTEM_PACKAGE}"],
                   cwd=BENCH_DIR, check=True)
    subprocess.run([str(ECO_BOOT_NATIVE), str(mlir), "-o", str(BENCH_BIN),
                    "--lowering-stats=false"], cwd=BENCH_DIR, check=True)


def json_block(stdout: str) -> dict | None:
    """The JSON the benchmark binary prints: the lines from "{" to "}". GC statistics follow it."""
    lines = stdout.split("\n")
    if "{" not in lines:
        return None
    start = lines.index("{")
    if "}" not in lines[start:]:
        return None
    return json.loads("\n".join(lines[start:lines.index("}", start) + 1]))


def workload_sizes() -> dict:
    out = subprocess.run([str(BENCH_BIN), "--list", "--json"], capture_output=True, text=True,
                         check=True).stdout
    return {w["name"]: w["size"] for w in json_block(out)["workloads"]}


# ---------------------------------------------------------------------------
# Running a cell
# ---------------------------------------------------------------------------

def run_workload(name: str, size: int, cfg_path: Path | None, args, tmp: Path) -> dict:
    env = dict(os.environ)
    env.pop("ECO_HEAP_CONFIG", None)
    if cfg_path is not None:
        env["ECO_HEAP_CONFIG"] = str(cfg_path)
    rss_file = tmp / "configs" / "peak-rss.txt"
    rss_file.unlink(missing_ok=True)
    cmd = ["/usr/bin/time", "-f", "%M", "-o", str(rss_file), str(BENCH_BIN), "--json",
           "--warmup", str(args.warmup), "--runs", str(args.runs), f"{name}={size}"]
    r = subprocess.run(cmd, capture_output=True, text=True, env=env, cwd=BENCH_DIR)
    row = {"workload": name, "size": size, "rc": r.returncode, "median_ms": "", "ok": False,
           "peak_kib": ""}
    block = json_block(r.stdout)
    if block and block.get("workloads"):
        w = block["workloads"][0]
        row["median_ms"] = w.get("medianMs", "")
        row["ok"] = bool(w.get("ok")) and r.returncode in (0, 1)
    if rss_file.exists():
        row["peak_kib"] = rss_file.read_text().strip().split("\n")[-1]
    if not row["ok"]:
        sys.stderr.write(f"  ! {name}: rc {r.returncode}, check failed or no result\n"
                         + r.stderr[-2000:])
    return row


def run_cells(group: Path, cells: list[dict], args) -> None:
    sizes = workload_sizes()
    names = SETS[args.set] + [w for w in args.extra or [] if w not in SETS[args.set]]
    missing = [n for n in names if n not in sizes]
    if missing:
        sys.exit(f"ERROR: unknown workloads {missing}")

    cfg_dir = group / "configs"
    cfg_dir.mkdir(exist_ok=True)
    raw = group / "runs_raw.tsv"
    done = {(r["cell"], r["rep"]) for r in hp._read_tsv_rows(raw)}

    # Controls go first, between every --control-every cells, and last.
    order = []
    controls = not args.no_controls
    for rep in range(args.repeat):
        rot = cells[rep % len(cells):] + cells[:rep % len(cells)] if cells else []
        if controls:
            order.append((rep, {}))
        for i, cfg in enumerate(rot, 1):
            order.append((rep, cfg))
            if controls and args.control_every and i % args.control_every == 0 and i < len(rot):
                order.append((rep, {}))
        if controls:
            order.append((rep, {}))
    # Several controls in one repetition are told apart by their position.
    seen = {}
    plan = []
    for rep, cfg in order:
        name = cell_name(cfg)
        k = seen.get((rep, name), 0)
        seen[(rep, name)] = k + 1
        plan.append((f"{rep}.{k}" if not cfg else str(rep), cfg, name))

    (group / "plan.json").write_text(json.dumps(
        {"workloads": names, "warmup": args.warmup, "runs": args.runs,
         "reference": str(args.reference.resolve()) if args.reference else None,
         "cells": [{"rep": r, "cell": n, "config": c} for r, c, n in plan]}, indent=2) + "\n")
    print(f"{len(plan)} cells x {len(names)} workloads -> {group}")
    if args.dry_run:
        for r, _, n in plan:
            print(f"  rep {r}: {n}")
        return

    for idx, (rep, cfg, name) in enumerate(plan, 1):
        if (name, rep) in done:
            continue
        cfg_path = None
        if cfg:
            cfg_path = cfg_dir / (name.replace(",", "__").replace("=", "-") + ".json")
            cfg_path.write_text(json.dumps(cfg, indent=2) + "\n")
        print(f"[{idx}/{len(plan)}] rep {rep} {name}", flush=True)
        for w in names:
            row = run_workload(w, sizes[w], cfg_path, args, group)
            row.update({"cell": name, "rep": rep})
            hp.append_tsv_row(raw, RAW_COLUMNS, row)
    write_report(group)


# ---------------------------------------------------------------------------
# Scoring and the report
# ---------------------------------------------------------------------------

def gmean(xs):
    xs = [x for x in xs if x and x > 0]
    return math.exp(sum(map(math.log, xs)) / len(xs)) if xs else None


def summarize(group: Path) -> list[dict]:
    rows = hp._read_tsv_rows(group / "runs_raw.tsv")
    by_cell: dict[str, dict[str, list[dict]]] = {}
    for r in rows:
        by_cell.setdefault(r["cell"], {}).setdefault(r["workload"], []).append(r)
    def med(rs, col):
        return hp._median([r[col] for r in rs if r["ok"] == "true"])

    if CONTROL in by_cell:
        ctrl = {w: (med(rs, "median_ms"), med(rs, "peak_kib"))
                for w, rs in by_cell[CONTROL].items()}
    else:
        # No control runs: the reference results file named in plan.json (eco native column).
        plan_path = group / "plan.json"
        ref = json.loads(plan_path.read_text()).get("reference") if plan_path.exists() else None
        if not ref:
            return []
        ctrl = {w["name"]: (w.get("ecoNative"),
                            w["ecoNativePeakMiB"] * 1024 if w.get("ecoNativePeakMiB") else None)
                for w in json.loads(Path(ref).read_text())["workloads"]}
    out = []
    for cell, ws in by_cell.items():
        ratios, scored, rss, direct = {}, {}, [], []
        valid = all(r["ok"] == "true" for rs in ws.values() for r in rs)
        for w, rs in ws.items():
            m, k = med(rs, "median_ms"), med(rs, "peak_kib")
            c, ck = ctrl.get(w, (None, None))
            if m is not None and c:
                ratios[w] = max(m, 0.5) / max(c, 0.5)  # 1 ms resolution: no zero divisions
                if c >= MIN_SCORED_MS:
                    scored[w] = ratios[w]
                    if w in DIRECT:
                        direct.append(ratios[w])
            if k and ck:
                rss.append(k / ck)
        worst = max(scored.items(), key=lambda kv: kv[1]) if scored else ("", None)
        out.append({
            "cell": cell,
            "config": cell,
            "valid": valid,
            "runs": max(len(rs) for rs in ws.values()),
            "gm_all": f"{gmean(scored.values()):.4f}" if scored else "",
            "gm_direct": f"{gmean(direct):.4f}" if direct else "",
            "worst": f"{worst[1]:.3f}" if worst[1] else "",
            "worst_workload": worst[0],
            "gm_rss": f"{gmean(rss):.4f}" if rss else "",
            "_ratios": ratios,
        })
    out.sort(key=lambda r: (r["cell"] != CONTROL, r["cell"]))
    return out


def write_report(group: Path) -> None:
    summary = summarize(group)
    if not summary:
        print("no control runs and no --reference: nothing to report")
        return
    hp.write_tsv(group / "summary.tsv", SUMMARY_COLUMNS, summary)
    plan = json.loads((group / "plan.json").read_text()) if (group / "plan.json").exists() else {}
    lines = [f"# String parameter sweep: {group.name}", "",
             f"Workloads: {len(plan.get('workloads', []))}, warm-up {plan.get('warmup')}, "
             f"runs {plan.get('runs')} (median per workload). Ratios are against the median of "
             "all control (default-config) runs, or the --reference file's native column when "
             "there are none; below 1.000 is faster. Workloads whose control "
             f"median is under {MIN_SCORED_MS} ms are left out of gm_all, gm_direct and worst.", "",
             "| Cell | Valid | gm_all | gm_direct | Worst | Worst workload | gm_rss |",
             "|---|---|---|---|---|---|---|"]
    for r in summary:
        lines.append(f"| {r['cell']} | {'yes' if r['valid'] else '**NO**'} | {r['gm_all']} | "
                     f"{r['gm_direct']} | {r['worst']} | {r['worst_workload']} | {r['gm_rss']} |")
    # Per-workload ratios for the direct set, one column per cell.
    cells = [r for r in summary if r["cell"] != CONTROL]
    if cells:
        lines += ["", "## Direct workloads (ratio to control)", "",
                  "| Workload | " + " | ".join(c["cell"] for c in cells) + " |",
                  "|---|" + "---|" * len(cells)]
        for w in DIRECT:
            vals = [f"{c['_ratios'][w]:.2f}" if w in c["_ratios"] else "-" for c in cells]
            lines.append(f"| {w} | " + " | ".join(vals) + " |")
    (group / "report.md").write_text("\n".join(lines) + "\n")
    print(f"wrote {group / 'report.md'}")


# ---------------------------------------------------------------------------
# Commands
# ---------------------------------------------------------------------------

def open_group(args, label: str) -> Path:
    machine, root = hp.resolve_paths(args)
    group, _ = hp.make_group_dir(root, machine, "sweep", label, args.resume_dir)
    (group / "args.json").write_text(json.dumps(
        {k: (str(v) if isinstance(v, Path) else v) for k, v in vars(args).items()},
        indent=2) + "\n")
    return group


def cmd_sweep(args) -> None:
    for p in args.params:
        if p not in RANGES:
            sys.exit(f"ERROR: unknown parameter {p}; known: {', '.join(RANGES)}")
    if args.values and len(args.params) != 1:
        sys.exit("ERROR: --values needs exactly one parameter")
    cells = []
    for p in args.params:
        values = [parse_value(v) for v in args.values.split(",")] if args.values else RANGES[p]
        # The default value is the control: it is not run again as a cell of its own.
        cells += [{p: v} for v in values if str(v) != str(DEFAULTS[p])]
    build(args.rebuild)
    group = open_group(args, args.label or "string-sweep-" + "+".join(args.params))
    run_cells(group, cells, args)


def best_values(folders: list[Path], top: int, score: str) -> dict:
    """The `top` best values of each parameter swept in `folders`, by `score` (lower is
    better), among valid cells; each list also holds the default."""
    found: dict[str, list[tuple[float, object]]] = {}
    for f in folders:
        for r in summarize(f):
            if r["cell"] == CONTROL or not r["valid"] or "," in r["cell"] or not r[score]:
                continue
            p, v = r["cell"].split("=", 1)
            found.setdefault(p, []).append((float(r[score]), parse_value(v)))
    out = {}
    for p, scored in found.items():
        scored.sort(key=lambda t: t[0])
        vals = [v for s, v in scored[:top] if s < 1.0]
        out[p] = [DEFAULTS[p]] + [v for v in vals if str(v) != str(DEFAULTS[p])]
    return out


def cmd_combine(args) -> None:
    if args.grid:
        grid = {}
        for part in args.grid.split(";"):
            p, vs = part.split("=", 1)
            if p not in RANGES:
                sys.exit(f"ERROR: unknown parameter {p}")
            grid[p] = [parse_value(v) for v in vs.split(",")]
    else:
        if not args.from_:
            sys.exit("ERROR: combine needs --from FOLDER (sweep results) or --grid")
        grid = best_values([Path(f).resolve() for f in args.from_], args.top, args.score)
    print("grid: " + "; ".join(f"{p}={','.join(map(str, v))}" for p, v in grid.items()))
    cells = []
    for combo in itertools.product(*grid.values()):
        cfg = {p: v for p, v in zip(grid, combo) if str(v) != str(DEFAULTS[p])}
        if cfg and len(cfg) >= args.min_changed:
            cells.append(cfg)
    build(args.rebuild)
    group = open_group(args, args.label or "string-combine")
    run_cells(group, cells, args)


def cmd_reference(args) -> None:
    """Runs the default config once over the pass and writes the medians as a run.mjs-style
    results JSON (`ecoNative`, `ecoNativePeakMiB`), for --reference."""
    build(args.rebuild)
    sizes = workload_sizes()
    names = SETS[args.set] + [w for w in args.extra or [] if w not in SETS[args.set]]
    tmp = args.out.resolve().parent
    (tmp / "configs").mkdir(parents=True, exist_ok=True)
    out = []
    for i, w in enumerate(names, 1):
        print(f"[{i}/{len(names)}] {w}", flush=True)
        r = run_workload(w, sizes[w], None, args, tmp)
        out.append({"name": w, "size": sizes[w], "ok": r["ok"],
                    "ecoNative": r["median_ms"] if r["ok"] else None,
                    "ecoNativePeakMiB": round(int(r["peak_kib"]) / 1024, 1) if r["peak_kib"] else None})
    args.out.write_text(json.dumps({"warmup": args.warmup, "runs": args.runs,
                                    "binary": str(BENCH_BIN), "workloads": out}, indent=2) + "\n")
    print(f"wrote {args.out}")


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--machine", help="machine name override")
    p.add_argument("--results-root", help="results root override")
    p.add_argument("--no-prompt", action="store_true",
                   help="fail rather than prompt when heap-profile.local.json is missing")
    sub = p.add_subparsers(dest="cmd", required=True)

    def common(sp):
        sp.add_argument("--set", choices=sorted(SETS), default="string",
                        help="workload pass: string (the 43 String workloads, default), "
                             "direct (the 9 reached directly), utf8 (string + Bytes text)")
        sp.add_argument("--extra", nargs="*", help="more workloads to add to the pass")
        sp.add_argument("--warmup", type=int, default=3)
        sp.add_argument("--runs", type=int, default=11)
        sp.add_argument("--repeat", type=int, default=1,
                        help="passes over all cells, the order rotated each time")
        sp.add_argument("--control-every", type=int, default=4,
                        help="a control cell after every N cells (0: only first and last)")
        sp.add_argument("--no-controls", action="store_true",
                        help="run no control cells; score against --reference instead")
        sp.add_argument("--reference", type=Path,
                        help="a run.mjs results JSON whose ecoNative medians are the reference "
                             "when there are no control runs")
        sp.add_argument("--rebuild", action="store_true",
                        help="rebuild the benchmark binary even when it looks fresh")
        sp.add_argument("--label", help="results folder label")
        sp.add_argument("--resume-dir", type=Path, help="continue an earlier folder")
        sp.add_argument("--dry-run", action="store_true", help="print the plan and stop")

    s = sub.add_parser("sweep", help="sweep each parameter on its own")
    s.add_argument("params", nargs="+", metavar="PARAM", help=", ".join(RANGES))
    s.add_argument("--values", help="comma-separated values instead of the default range")
    common(s)

    c = sub.add_parser("combine", help="combinations of the best values")
    c.add_argument("--from", dest="from_", nargs="*", help="sweep result folders to pick from")
    c.add_argument("--top", type=int, default=2,
                   help="best values per parameter taken, besides the default (only those "
                        "faster than the control)")
    c.add_argument("--score", choices=["gm_all", "gm_direct"], default="gm_all")
    c.add_argument("--grid", help='explicit grid, e.g. "string_flatten_limit=64K,128K;'
                                  'string_append_rope_min=8K,16K"')
    c.add_argument("--min-changed", type=int, default=2,
                   help="skip combinations changing fewer parameters (single changes were "
                        "measured by the sweeps)")
    common(c)

    r = sub.add_parser("report", help="rewrite a folder's report.md")
    r.add_argument("dir", type=Path)

    f = sub.add_parser("reference", help="run the default config once; write a --reference JSON")
    f.add_argument("out", type=Path, help="the JSON file to write")
    common(f)

    b = sub.add_parser("build", help="(re)build the benchmark binary only")
    b.add_argument("--rebuild", action="store_true")
    return p


def main() -> None:
    args = build_parser().parse_args()
    if args.cmd == "sweep":
        cmd_sweep(args)
    elif args.cmd == "combine":
        cmd_combine(args)
    elif args.cmd == "report":
        write_report(args.dir.resolve())
    elif args.cmd == "reference":
        cmd_reference(args)
    elif args.cmd == "build":
        build(args.rebuild)


if __name__ == "__main__":
    main()
