#!/usr/bin/env python3
"""Names locality gate (plans/incremental-front-end-01-stable-names.md, step N8; R4 of the
stable-names design): a name may change only if its owner's input changed.

    locality.py --compiler BIN --base SRC [--work DIR] [--template DIR] [--gaps FILE]
                [--no-monokeys] [--reuse-base] [--keep] FIXTURE...

BIN is an eco compiler with `names.dump` (step N8 or later). SRC is a compiler source tree (the
directory holding Terminal/Main.elm), e.g. a snapshot's compiler/src. Each FIXTURE is one of

    <file>.patch   a unified diff against SRC, applied with `patch -p1` from SRC's root
                   (the fixtures/ directory beside this script)
    x12:eN         X1/X12 edit eN (../x12/edit-diffs/eN.diff, applied with -p5)
    x13:eN         X13 edit eN (../x13-factdb/run_x13.py EDITS: text replacements)
    tree:<dir>     an already edited source tree

The script builds SRC once and each fixture once, as a cold optimized self-compile into a fresh
project directory under WORK, with the config

    { "names": { "dump": ..., "monoKeys": true, "monoKeysDump": ... } }

(`names.dump` and `names.monoKeys` change nothing that is emitted). It then compares the two
names dumps row by row. A dump row is `kind key owner name [extra]`
(Compiler/GenerateMlir/NamesDump.elm). For each fixture it reports the names removed and added,
by kind and by owner, and classifies every removed name:

  explained   its root owner's input changed: the owning global's definition (from the
              monoKeys dump's normalised body hashes, which hold no source position) changed,
              appeared or disappeared; or, for a spec, a source lambda its key names
              (`in=` column) no longer exists after the edit (that lambda was itself edited);
              or, for a name owned by a symbol, that owner symbol disappeared (counted where
              the owner is)
  moved       not explained, and the same entity is still there under another name: a spec
              of the same global with the same shape (its key with each source lambda written
              by its holder alone), a closure, tail function, lazy thunk, CAF or hoist whose
              owner symbol is still there, a source lambda whose holder did not change, or a
              row with the same kind, key and owner and another name
  dropped     not explained and no counterpart: a spec or type no longer demanded (reported,
              not a failure: it is not a rename)

A moved name FAILS the gate unless it matches a documented gap in the gaps file (lines
`fixture-glob <TAB> kind <TAB> owner-regex <TAB> reason`; `#` comments). Exit status 1 when a
fixture fails or does not build.

Without monoKeys (`--no-monokeys`) a definition counts as changed when its module's file differs.
"""

import argparse
import fnmatch
import json
import os
import re
import shutil
import subprocess
import sys
import time
from collections import Counter, defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
EXPERIMENTS = os.path.dirname(HERE)


# ---------------------------------------------------------------- building

def make_project(template, src_dir, proj):
    os.makedirs(proj, exist_ok=True)
    for f in ("elm.json", "heap-config.json"):
        shutil.copy(os.path.join(template, f), os.path.join(proj, f))
    for d in ("share", "src-kernel", "version"):
        target = os.path.realpath(os.path.join(template, d))
        os.symlink(target, os.path.join(proj, d))
    shutil.copytree(src_dir, os.path.join(proj, "src"), symlinks=False)


def apply_fixture(fixture, src):
    """Applies a fixture to the source tree `src` (a real copy). Returns None or an error."""
    if fixture.startswith("x12:"):
        diff = os.path.join(EXPERIMENTS, "x12", "edit-diffs", fixture[4:] + ".diff")
        return run_patch(diff, src, 5)
    if fixture.startswith("x13:"):
        sys.path.insert(0, os.path.join(EXPERIMENTS, "x13-factdb"))
        saved = sys.argv
        sys.argv = [saved[0]]
        try:
            import run_x13
        finally:
            sys.argv = saved
        for name, _desc, changes in run_x13.EDITS:
            if name != fixture[4:]:
                continue
            for path, old, new in changes:
                if not path.startswith("src/"):
                    return f"{path}: not under src/"
                p = os.path.join(src, path[4:])
                text = open(p).read()
                if old is run_x13.APPEND:
                    text = text + new
                else:
                    if text.count(old) != 1:
                        return f"{path}: {text.count(old)} occurrences of the edited text"
                    text = text.replace(old, new)
                with open(p, "w") as f:
                    f.write(text)
            return None
        return f"no X13 edit {fixture[4:]}"
    if fixture.startswith("tree:"):
        return "tree fixtures are copied, not applied"
    return run_patch(os.path.abspath(fixture), src, 1)


def run_patch(diff, src, strip):
    if not os.path.exists(diff):
        return f"{diff}: missing"
    dry = subprocess.run(["patch", f"-p{strip}", "--dry-run", "-s", "-d", src, "-i", diff],
                         capture_output=True, text=True)
    if dry.returncode != 0:
        return "does not apply: " + (dry.stdout + dry.stderr).strip().splitlines()[0]
    subprocess.run(["patch", f"-p{strip}", "-s", "-d", src, "-i", diff], check=True)
    return None


def build(compiler, proj, out, monokeys):
    os.makedirs(out, exist_ok=True)
    cfg = {"names": {"dump": os.path.join(out, "names.txt")}}
    if monokeys:
        cfg["names"]["monoKeys"] = True
        cfg["names"]["monoKeysDump"] = os.path.join(out, "monokeys.txt")
    cfg_path = os.path.join(out, "config.json")
    with open(cfg_path, "w") as f:
        json.dump(cfg, f)
    env = dict(os.environ, ECO_MONO_ENGINE="solver", ECO_MONO_LSS="1")
    cmd = [compiler, "make", "--optimize", "--stats", "--config", cfg_path,
           "--kernel-package", "eco/compiler",
           "--local-package", "eco/kernel=/work/eco-kernel",
           "--local-package", "eco/system=/work/system-kernel",
           "--output=" + os.path.join(out, "out.mlir"),
           os.path.join(proj, "src", "Terminal", "Main.elm")]
    t0 = time.time()
    with open(os.path.join(out, "stdout.txt"), "w") as so, open(os.path.join(out, "stderr.txt"), "w") as se:
        rc = subprocess.run(cmd, cwd=proj, env=env, stdout=so, stderr=se).returncode
    return rc, time.time() - t0


# ---------------------------------------------------------------- reading dumps

def load_names(path):
    rows = []
    for line in open(path):
        f = line.rstrip("\n").split("\t")
        if len(f) < 4:
            continue
        rows.append({"kind": f[0], "key": f[1], "owner": f[2], "name": f[3],
                     "extra": f[4] if len(f) > 4 else ""})
    return rows


def load_monokeys(path):
    defs, specs = {}, set()
    if not path or not os.path.exists(path):
        return None, None
    for line in open(path):
        f = line.rstrip("\n").split("\t")
        if f[0] == "def":
            defs[f[1]] = f[2]
        elif f[0] == "spec":
            specs.add((f[1], f[2]))
    return defs, specs


def extra_field(row, name):
    for part in row["extra"].split(" "):
        if part.startswith(name + "="):
            return part[len(name) + 1:]
    return None


class Dump:
    def __init__(self, rows):
        self.rows = rows
        self.by_name = {}
        for r in rows:
            self.by_name[(r["kind"], r["name"])] = r
        self.global_of = {}       # spec/caf/hoist symbol -> root global
        self.lambda_owner = {}    # closure symbol -> owner symbol
        self.srclambdas = set()
        self.spec_shapes = defaultdict(set)   # owner global -> shapes
        self.kko = {}             # (kind, key, owner) -> name
        for r in rows:
            k = r["kind"]
            if k in ("spec", "legacy"):
                self.global_of[r["name"]] = r["owner"]
                shape = extra_field(r, "shape") or r["key"]
                self.spec_shapes[r["owner"]].add(shape)
            elif k == "lambda":
                self.lambda_owner[r["name"]] = r["owner"]
            elif k == "srclambda":
                self.srclambdas.add(r["key"])
            self.kko[(k, r["key"], r["owner"])] = r["name"]
        for r in rows:
            if r["kind"] in ("caf", "hoist"):
                self.global_of.setdefault(r["name"], None)
        # caf and hoist owners may chain (a hoist owned by a CAF): resolve them.
        for _ in range(4):
            for r in rows:
                if r["kind"] in ("caf", "hoist") and self.global_of.get(r["name"]) is None:
                    self.global_of[r["name"]] = self.global_of.get(r["owner"])
        self.symbols = set(self.global_of) | set(self.lambda_owner)

    def resolve(self, sym):
        """The root global of a function symbol: a spec, CAF, hoist or closure symbol, possibly
        with `$cap`, `$sret`, ... suffixes."""
        seen = 0
        while sym and seen < 8:
            seen += 1
            if sym in self.global_of:
                return self.global_of[sym]
            if sym in self.lambda_owner:
                sym = self.lambda_owner[sym]
                continue
            if "$" in sym:
                sym = sym[:sym.rfind("$")]
                continue
            return None
        return None

    def has_symbol(self, sym):
        while sym:
            if sym in self.symbols:
                return True
            if "$" not in sym:
                return False
            sym = sym[:sym.rfind("$")]
        return False


def root_owner(dump, row):
    k = row["kind"]
    if k in ("spec", "legacy"):
        return row["owner"]
    if k == "srclambda":
        return row["owner"].rstrip("#")
    if k == "typekey":
        return None
    return dump.resolve(row["owner"])


# ---------------------------------------------------------------- comparing

def changed_defs(base_defs, edit_defs):
    names = set(base_defs) | set(edit_defs)
    return {n for n in names if base_defs.get(n) != edit_defs.get(n)}


def module_changed_defs(base_src, edit_src, dumps):
    """Without monoKeys: every global of a module whose file differs."""
    changed_mods = set()
    for root, _dirs, files in os.walk(edit_src):
        for fn in files:
            if not fn.endswith(".elm"):
                continue
            p = os.path.join(root, fn)
            rel = os.path.relpath(p, edit_src)
            q = os.path.join(base_src, rel)
            if not os.path.exists(q) or open(p, "rb").read() != open(q, "rb").read():
                changed_mods.add(rel[:-4].replace("/", "."))
    out = set()
    for d in dumps:
        for g in set(d.global_of.values()):
            if g and "/" in g and g.split("/", 2)[2].rsplit(".", 1)[0] in changed_mods:
                out.add(g)
    return out


def load_gaps(path):
    gaps = []
    if not path or not os.path.exists(path):
        return gaps
    for line in open(path):
        line = line.rstrip("\n")
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        f = line.split("\t")
        if len(f) >= 4:
            gaps.append((f[0], f[1], re.compile(f[2]), f[3]))
    return gaps


def gap_for(gaps, fixture, row):
    for fx, kind, rx, reason in gaps:
        if fnmatch.fnmatch(fixture, fx) and (kind == "*" or kind == row["kind"]) and rx.search(row["owner"]):
            return reason
    return None


def compare(fixture, base, edit, changed, gaps):
    res = {"removed": Counter(), "added": Counter(), "explained": Counter(), "follows_owner": Counter(),
           "moved": Counter(), "dropped": Counter(), "gap": Counter(),
           "fail_rows": [], "gap_rows": [], "dropped_rows": [], "removed_by_owner": Counter(),
           "added_by_owner": Counter()}
    base_names = set(base.by_name)
    edit_names = set(edit.by_name)
    for kn in sorted(edit_names - base_names):
        r = edit.by_name[kn]
        res["added"][r["kind"]] += 1
        res["added_by_owner"][(r["kind"], root_owner(edit, r) or r["owner"])] += 1
    for kn in sorted(base_names - edit_names):
        r = base.by_name[kn]
        k = r["kind"]
        res["removed"][k] += 1
        owner = root_owner(base, r)
        res["removed_by_owner"][(k, owner or r["owner"])] += 1
        if owner is not None and owner in changed:
            res["explained"][k] += 1
            continue
        if k == "spec":
            ins = extra_field(r, "in")
            if ins and ins != "-" and any(t not in edit.srclambdas for t in ins.split(",")):
                res["explained"][k] += 1
                continue
        if k in ("caf", "hoist", "lambda", "tail", "lazy") and not edit.has_symbol(r["owner"]):
            res["follows_owner"][k] += 1
            continue
        if k in ("spec", "legacy"):
            shape = extra_field(r, "shape") or r["key"]
            moved = shape in edit.spec_shapes.get(r["owner"], set())
        elif k == "typekey":
            moved = (k, r["key"], r["owner"]) in edit.kko
        else:
            moved = True
        if not moved:
            res["dropped"][k] += 1
            res["dropped_rows"].append(r)
            continue
        reason = gap_for(gaps, fixture, r)
        if reason:
            res["gap"][k] += 1
            res["gap_rows"].append((r, reason))
        else:
            res["moved"][k] += 1
            res["fail_rows"].append(r)
    return res


def mk_spec_diff(base_specs, edit_specs):
    if base_specs is None or edit_specs is None:
        return None
    return {"appeared": sorted(edit_specs - base_specs), "disappeared": sorted(base_specs - edit_specs)}


# ---------------------------------------------------------------- main

def fixture_name(fx):
    if ":" in fx and not os.path.exists(fx):
        return fx.replace(":", "-").replace("/", "_")
    return os.path.splitext(os.path.basename(fx.rstrip("/")))[0]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--compiler", required=True)
    ap.add_argument("--base", required=True, help="compiler source tree (holds Terminal/Main.elm)")
    ap.add_argument("--work", default="/tmp/names-locality")
    ap.add_argument("--template", default="/work/build/compiler/build-kernel",
                    help="project directory to take elm.json, heap-config.json, share, src-kernel, version from")
    ap.add_argument("--gaps", default=os.path.join(HERE, "gaps.tsv"))
    ap.add_argument("--no-monokeys", action="store_true")
    ap.add_argument("--reuse-base", action="store_true", help="reuse WORK/base if it was built")
    ap.add_argument("--keep", action="store_true", help="keep each fixture's project directory")
    ap.add_argument("--show", type=int, default=15, help="rows to list per failing or dropped group")
    ap.add_argument("fixtures", nargs="+")
    a = ap.parse_args()

    compiler = os.path.abspath(a.compiler)
    base_src = os.path.abspath(a.base)
    work = os.path.abspath(a.work)
    os.makedirs(work, exist_ok=True)
    monokeys = not a.no_monokeys
    gaps = load_gaps(a.gaps)
    trash = os.path.join(work, "trash")

    def fresh(path):
        if os.path.exists(path):
            os.makedirs(trash, exist_ok=True)
            os.rename(path, os.path.join(trash, os.path.basename(path) + "." + str(time.time_ns())))

    base_out = os.path.join(work, "base", "out")
    if not (a.reuse_base and os.path.exists(os.path.join(base_out, "names.txt"))):
        fresh(os.path.join(work, "base"))
        make_project(a.template, base_src, os.path.join(work, "base", "proj"))
        rc, secs = build(compiler, os.path.join(work, "base", "proj"), base_out, monokeys)
        print(f"base: rc={rc} {secs:.0f}s", flush=True)
        if rc != 0:
            print(f"base build failed; see {base_out}/stderr.txt")
            return 2
        if not a.keep:
            fresh(os.path.join(work, "base", "proj"))
    base = Dump(load_names(os.path.join(base_out, "names.txt")))
    base_defs, base_specs = load_monokeys(os.path.join(base_out, "monokeys.txt"))

    summary = []
    status = 0
    report = []
    for fx in a.fixtures:
        name = fixture_name(fx)
        d = os.path.join(work, name)
        fresh(d)
        proj = os.path.join(d, "proj")
        if fx.startswith("tree:"):
            make_project(a.template, os.path.abspath(fx[5:]), proj)
            err = None
        else:
            make_project(a.template, base_src, proj)
            err = apply_fixture(fx, os.path.join(proj, "src"))
        if err:
            print(f"{name}: SKIPPED ({err})", flush=True)
            summary.append({"fixture": name, "status": "skipped", "why": err})
            continue
        out = os.path.join(d, "out")
        rc, secs = build(compiler, proj, out, monokeys)
        if rc != 0:
            print(f"{name}: BUILD FAILED rc={rc} ({out}/stderr.txt)", flush=True)
            summary.append({"fixture": name, "status": "build-failed"})
            status = 1
            continue
        edit = Dump(load_names(os.path.join(out, "names.txt")))
        edit_defs, edit_specs = load_monokeys(os.path.join(out, "monokeys.txt"))
        if base_defs is not None and edit_defs is not None:
            changed = changed_defs(base_defs, edit_defs)
        else:
            changed = module_changed_defs(base_src, os.path.join(proj, "src"), [base, edit])
        res = compare(name, base, edit, changed, gaps)
        mk = mk_spec_diff(base_specs, edit_specs)
        ok = sum(res["moved"].values()) == 0
        if not ok:
            status = 1
        lines = [f"== {name} ({fx}): {'PASS' if ok else 'FAIL'}  build {secs:.0f}s",
                 f"   changed definitions ({len(changed)}): {', '.join(sorted(changed)[:8])}{' ...' if len(changed) > 8 else ''}"]
        kinds = sorted(set(res["removed"]) | set(res["added"]))
        lines.append("   kind        removed  added  explained  follows-owner  dropped  gap  moved")
        for k in kinds:
            lines.append(f"   {k:<10} {res['removed'][k]:>8} {res['added'][k]:>6} {res['explained'][k]:>10}"
                         f" {res['follows_owner'][k]:>14} {res['dropped'][k]:>8} {res['gap'][k]:>4} {res['moved'][k]:>6}")
        if mk is not None:
            lines.append(f"   monoKeys filing keys: {len(mk['appeared'])} appeared, {len(mk['disappeared'])} disappeared")
            for g, fk in mk["disappeared"][:a.show]:
                lines.append(f"      - {g} {fk}")
        lines.append("   removed by owner:")
        for (k, o), n in sorted(res["removed_by_owner"].items(), key=lambda x: (-x[1], x[0]))[:a.show]:
            lines.append(f"      {n:>5} {k:<9} {o}")
        lines.append("   added by owner:")
        for (k, o), n in sorted(res["added_by_owner"].items(), key=lambda x: (-x[1], x[0]))[:a.show]:
            lines.append(f"      {n:>5} {k:<9} {o}")
        if res["fail_rows"]:
            lines.append("   MOVED (unexplained renames):")
            by_owner = defaultdict(list)
            for r in res["fail_rows"]:
                by_owner[(r["kind"], r["owner"])].append(r["name"])
            for (k, o), ns in sorted(by_owner.items()):
                lines.append(f"      {k} {o}: {len(ns)}  e.g. {ns[0]}")
        if res["gap_rows"]:
            lines.append("   documented gaps:")
            for r, why in res["gap_rows"][:a.show]:
                lines.append(f"      {r['kind']} {r['owner']} {r['name']}  [{why}]")
        if res["dropped_rows"]:
            lines.append("   dropped (no counterpart, not a rename):")
            for r in res["dropped_rows"][:a.show]:
                lines.append(f"      {r['kind']} {r['owner']} {r['name']}")
        text = "\n".join(lines)
        print(text, flush=True)
        report.append(text)
        summary.append({"fixture": name, "status": "pass" if ok else "fail", "build_s": round(secs),
                        "changed_defs": len(changed),
                        "removed": dict(res["removed"]), "added": dict(res["added"]),
                        "explained": dict(res["explained"]), "follows_owner": dict(res["follows_owner"]),
                        "dropped": dict(res["dropped"]), "gap": dict(res["gap"]), "moved": dict(res["moved"]),
                        "mk_appeared": None if mk is None else len(mk["appeared"]),
                        "mk_disappeared": None if mk is None else len(mk["disappeared"])})
        if not a.keep:
            fresh(proj)
    with open(os.path.join(work, "report.txt"), "w") as f:
        f.write("\n\n".join(report) + "\n")
    with open(os.path.join(work, "summary.json"), "w") as f:
        json.dump(summary, f, indent=1)
    print("\nfixture                     status        removed  added  moved  gap  mk+  mk-")
    for s in summary:
        if s["status"] in ("pass", "fail"):
            print(f"{s['fixture']:<27} {s['status']:<12} {sum(s['removed'].values()):>8} {sum(s['added'].values()):>6}"
                  f" {sum(s['moved'].values()):>6} {sum(s['gap'].values()):>4} {s['mk_appeared']!s:>4} {s['mk_disappeared']!s:>4}")
        else:
            print(f"{s['fixture']:<27} {s['status']}")
    return status


if __name__ == "__main__":
    sys.exit(main())
