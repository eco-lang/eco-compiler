#!/usr/bin/env python3
"""X7b owner-census analysis.

Reads the JSON-lines dump that the instrumented compiler writes with
ECO_INC_OWNER_CENSUS=<path> (plus <path>.imports.jsonl for the import graph)
and prints the X7b tables:

  1. ownership under rules R (X7), K (key ownership, normalized) and Ks (strict)
  2. owner validity against the module import closure
  3. per-owner discovery reachability / self-derivable roots
  4. duplication (variant A, A+C)
  5. post-drain settles per owner (R, K), name- vs global-keyed varCtor cells,
     and the consumers (blast radius) of a whole-program link-time settle
  6. number-taint (superTable) cross-owner reads

Run with `python3 -I analyze.py <census.jsonl> [--imports F] [--eco-home D]`,
or `python3 -I analyze.py --self-test`. See X7B-INSTRUMENTATION.md.
"""

import argparse
import collections
import json
import os
import re
import sys

DEFAULT_IMPORTS = [
    "Basics", "List", "Maybe", "Result", "String", "Char", "Tuple", "Debug",
    "Platform", "Platform.Cmd", "Platform.Sub",
]

RULES = ("R", "K", "Ks", "Kh")
DIFF_NAMES = ["narrower", "wider", "incomparable", "ownerWrites", "ownerLoses",
              "otherDiff", "topKind", "shape"]


# --------------------------------------------------------------------------
# loading
# --------------------------------------------------------------------------

class Census:
    def __init__(self):
        self.meta = {}
        self.specs = {}          # id -> dict
        self.canon = {}          # "mod.name" -> (kind, sigMemo, [normalized canonical keys])
        self.edges = []          # (r, c, code, n)
        self.roots = []          # (kind, spec, extra)
        self.seeds = []
        self.members = {}        # mid -> (tag, module, name)
        self.lam_mods = {}       # mid -> [modules whose nodes hold the source lambda] ('l' members)
        self._hosts = None       # mid -> {home modules of specs whose body holds a closure of it}
        self.use = {}            # mod -> [mods]
        self.harvest = []        # (spec, [keys])
        self.lic = []            # (spec, flipped, [keys])
        self.mv = []             # (spec, [(key, isNum)], [annIds])
        self.flex = []           # (r, m)
        self.settle = []         # (tag, spec, wrote, sane, fields)
        self.cost = {}           # spec -> inliner cost (pruned graph)
        # import file
        self.root_pkg = None
        self.project = None      # project root directory
        self.locals = {}         # raw -> (deps, path)
        self.foreign = {}        # raw -> pkg
        self.pkgs = {}           # pkg -> (version, dir)


def load(census_path, imports_path=None):
    c = Census()
    with open(census_path, encoding="utf-8") as f:
        for ln in f:
            ln = ln.strip()
            if not ln:
                continue
            v = json.loads(ln)
            if isinstance(v, dict):
                if v.get("t") == "s":
                    c.specs[v["id"]] = v
                continue
            tag = v[0]
            if tag == "meta":
                c.meta = v[1]
            elif tag == "canon":
                c.canon[v[1]] = (v[2], v[3], v[4])
            elif tag == "e":
                c.edges.append((v[1], v[2], v[3], v[4]))
            elif tag == "root":
                c.roots.append((v[1], v[2], v[3] if len(v) > 3 else None))
            elif tag == "seed":
                c.seeds.append(v[1])
            elif tag == "mem":
                c.members[v[1]] = (v[2], v[3], v[4])
                if len(v) > 5:
                    c.lam_mods[v[1]] = v[5]
            elif tag == "use":
                c.use[v[1]] = v[2]
            elif tag == "hv":
                c.harvest.append((v[1], v[2]))
            elif tag == "lic":
                c.lic.append((v[1], v[2], v[3]))
            elif tag == "mv":
                c.mv.append((v[1], [(k, n) for k, n in v[2]], v[3]))
            elif tag == "flex":
                c.flex.append((v[1], v[2]))
            elif tag == "sr":
                c.settle.append((v[1], v[2], v[3], v[4], v[5]))
            elif tag == "cost":
                c.cost[v[1]] = v[2]
    # Kh (offline variant of K): a key that departs from the canonical seed key
    # only in its head arrow's set counts as canonical.
    for sp in c.specs.values():
        if sp.get("cK") == 0 and "nk" in sp:
            cn = c.canon.get(gkey(sp))
            if cn is not None and classify_key_diff(sp["nk"], cn[2]) == "head":
                sp["_headOnly"] = True
    if imports_path is None:
        cand = census_path + ".imports.jsonl"
        imports_path = cand if os.path.exists(cand) else None
    if imports_path:
        with open(imports_path, encoding="utf-8") as f:
            for ln in f:
                ln = ln.strip()
                if not ln:
                    continue
                v = json.loads(ln)
                if v[0] == "root":
                    c.root_pkg = v[1]
                elif v[0] == "project":
                    c.project = v[1]
                elif v[0] == "local":
                    c.locals[v[1]] = (v[2], v[3])
                elif v[0] == "foreign":
                    c.foreign[v[1]] = v[2]
                elif v[0] == "pkg":
                    c.pkgs[v[1]] = (v[2], v[3])
    return c


# --------------------------------------------------------------------------
# helpers
# --------------------------------------------------------------------------

def pct(a, b):
    return "n/a" if b == 0 else "%.2f%%" % (100.0 * a / b)


def gkey(s):
    return s["m"] + "." + s["n"]


def pkg_of(mod):
    return mod.split(":", 1)[0] if ":" in mod else ""


def table(rows, header=None):
    rows = [[str(x) for x in r] for r in rows]
    if header:
        rows = [list(header)] + rows
    if not rows:
        return ""
    w = [max(len(r[i]) for r in rows) for i in range(len(rows[0]))]
    out = []
    for k, r in enumerate(rows):
        out.append("  " + "  ".join(x.ljust(w[i]) if i == 0 else x.rjust(w[i]) for i, x in enumerate(r)))
        if header and k == 0:
            out.append("  " + "  ".join("-" * w[i] for i in range(len(w))))
    return "\n".join(out)


def section(title):
    print()
    print("=" * 78)
    print(title)
    print("=" * 78)


# --------------------------------------------------------------------------
# ownership
# --------------------------------------------------------------------------

def forward(c):
    fwd = collections.defaultdict(set)
    requested = set()
    for r, cc, code, n in c.edges:
        fwd[r].add(cc)
        requested.add(cc)
    return fwd, requested


def is_global(s):
    return s["k"] != "accessor" and s["k"] != "none"


def home_owned(s, rule):
    if not is_global(s) or s["gen"]:
        return False
    if rule == "R":
        return not s["aS"]
    if rule == "K":
        return s["cK"] == 1
    if rule == "Ks":
        return s["cKs"] == 1
    if rule == "Kh":
        return s["cK"] == 1 or s.get("_headOnly", False)
    raise ValueError(rule)


def compute_owners(c, rule, fwd=None, requested=None):
    """Fixpoint union over enqueue edges, exactly as OwnerCensus.computeOwners."""
    if fwd is None:
        fwd, requested = forward(c)
    main = c.meta.get("mainModule")
    owners = {}
    fixed = set()
    work = []
    for i, s in c.specs.items():
        ho = home_owned(s, rule)
        root = ho or (s["m"] != "" and i not in requested)
        if root:
            owners[i] = {s["m"]}
            fixed.add(i)
            work.append(i)
        else:
            owners[i] = set()
    work.append(-1)
    while work:
        p = work.pop()
        op = {main} if p < 0 else owners.get(p, set())
        if not op:
            continue
        for cc in fwd.get(p, ()):
            if cc < 0 or cc in fixed or cc not in owners:
                continue
            cur = owners[cc]
            if not op <= cur:
                cur |= op
                work.append(cc)
    return owners


def ownership_section(c, owners, fwd, requested):
    section("1. OWNERSHIP (rules R = X7, K = key/normalized, Ks = key/strict, Kh = K ignoring the head set)")
    specs = c.specs
    rows = []
    for rule in RULES:
        o = owners[rule]
        n = len(specs)
        home = sum(1 for s in specs.values() if home_owned(s, rule))
        multi = sum(1 for i in specs if len(o[i]) > 1)
        orphan = sum(1 for i in specs if len(o[i]) == 0)
        copies = sum(max(1, len(o[i])) for i in specs)
        size = sum(specs[i].get("sz", 0) for i in specs)
        sizeA = sum(specs[i].get("sz", 0) * max(1, len(o[i])) for i in specs)
        cost = sum(c.cost.get(i, 0) for i in specs)
        costA = sum(c.cost.get(i, 0) * max(1, len(o[i])) for i in specs if i in c.cost)
        mx = max((len(o[i]) for i in specs), default=0)
        rows.append([rule, n, home, n - home, multi, pct(multi, n), orphan, copies,
                     "x%.3f" % (copies / n if n else 0), "x%.3f" % (sizeA / size if size else 0),
                     "x%.3f" % (costA / cost if cost else 0) if c.cost else "-", mx])
    print(table(rows, ["rule", "specs", "home", "req", "multiOwner", "share", "orphan",
                       "A-copies", "copyF", "nodesF", "costF", "maxOwn"]))

    # cross-check against the compiler's own owner sets
    for rule, fld in (("R", "oR"), ("K", "oK"), ("Ks", "oKs")):  # Kh is offline-only
        bad = sum(1 for i, s in specs.items() if set(s.get(fld, [])) != owners[rule][i])
        print("  check: %s owners recomputed offline differ from the compiler's on %d specs" % (rule, bad))

    # K vs R
    ng = [s for s in specs.values() if is_global(s) and not s["gen"]]
    print()
    print("  non-generic global specs: %d" % len(ng))
    print("    R-home: %d   K-home: %d   Ks-home: %d   Kh-home: %d" % (
        sum(1 for s in ng if home_owned(s, "R")), sum(1 for s in ng if home_owned(s, "K")),
        sum(1 for s in ng if home_owned(s, "Ks")), sum(1 for s in ng if home_owned(s, "Kh"))))
    print("    R-home but K-requester (caller-shaped keys R misses): %d" % sum(
        1 for s in ng if home_owned(s, "R") and not home_owned(s, "K")))
    print("    K-home but R-requester: %d" % sum(1 for s in ng if home_owned(s, "K") and not home_owned(s, "R")))
    print("    budget-widened creation demands: %d" % sum(1 for s in specs.values() if s.get("wid")))
    print("    non-generic globals without a canonical key computed: %d specs" % sum(
        1 for s in ng if gkey(s) not in c.canon))

    # home-owned specs per global
    for rule in ("R", "K"):
        per = collections.Counter(gkey(s) for s in ng if home_owned(s, rule))
        multi = {g: k for g, k in per.items() if k > 1}
        print("  %s: non-generic globals with >1 home-owned spec: %d (%d extra specs)" % (
            rule, len(multi), sum(k - 1 for k in multi.values())))
        for g, k in sorted(multi.items(), key=lambda x: -x[1])[:5]:
            print("      %3d  %s" % (k, g))

    # where caller-shaped (non-canonical) keys differ from the canonical ones
    kinds = collections.Counter()
    examples = collections.defaultdict(list)
    for s in ng:
        if s["cK"] == 0:
            cn = c.canon.get(gkey(s))
            if cn is None or "nk" not in s:
                kinds["noCanon"] += 1
                continue
            k = classify_key_diff(s["nk"], cn[2])
            kinds[k] += 1
            if len(examples[k]) < 3:
                examples[k].append((gkey(s), s["nk"][:200], cn[2][0][:200] if cn[2] else ""))
    print("  K-requester non-generic specs by where the key departs from the canonical seed key:")
    for k, v in kinds.most_common():
        print("      %-28s %d" % (k, v))
        for g, a, b in examples[k]:
            print("          %s\n            key  : %s\n            canon: %s" % (g, a, b))

    # top multi-owner globals under K
    print("  top multi-owner globals under K (max owners of one spec):")
    best = {}
    for i, s in specs.items():
        k = len(owners["K"][i])
        g = gkey(s) if is_global(s) else s["n"]
        if k > best.get(g, 0):
            best[g] = k
    for g, k in sorted(best.items(), key=lambda x: -x[1])[:10]:
        print("      %4d  %s" % (k, g))

    # edges
    print()
    rows = []
    for rule in RULES:
        o = owners[rule]
        req = homeSame = homeCross = 0
        crossJoin = crossChanged = 0
        for r, cc, code, n in c.edges:
            if cc not in specs:
                continue
            s = specs[cc]
            ro = {c.meta.get("mainModule")} if r < 0 else o.get(r, set())
            if home_owned(s, rule):
                if ro and all(x == s["m"] for x in ro):
                    homeSame += 1
                else:
                    homeCross += 1
            else:
                req += 1
            if (code & 7) in (2, 3) and not ro <= o.get(cc, set()):
                crossJoin += 1
                if (code & 7) == 3:
                    crossChanged += 1
        tot = req + homeSame + homeCross
        rows.append([rule, tot, req, homeSame, homeCross, pct(homeCross, tot), crossJoin, crossChanged])
    print(table(rows, ["rule", "edges(r,c,code)", "toReqOwned", "toHomeSameMod", "toHomeOtherMod",
                       "cross%", "joinsFromForeignOwner", "changedJoinsForeign"]))
    print("  (edges are distinct (requester, callee, hit-code) triples; joins = hit codes 2/3)")

    # home-owned specs demanded only by other modules
    reqs = collections.defaultdict(set)
    for r, cc, code, n in c.edges:
        reqs[cc].add(r)
    for rule in ("R", "K"):
        o = owners[rule]
        only = some = 0
        for i, s in specs.items():
            if not home_owned(s, rule):
                continue
            ro = set()
            for r in reqs.get(i, ()):
                ro |= ({c.meta.get("mainModule")} if r < 0 else o.get(r, set()))
            if any(x != s["m"] for x in ro):
                some += 1
            if ro and s["m"] not in ro:
                only += 1
        print("  %s: home-owned specs demanded by another module: %d, ONLY by other modules: %d" % (rule, some, only))

    # coverage of body references by the enqueue log
    ok = missing = 0
    miss_ex = []
    for i, s in specs.items():
        have = fwd.get(i, set())
        for ref in s.get("refs", []):
            if ref == i or ref in have:
                ok += 1
            else:
                missing += 1
                if len(miss_ex) < 5:
                    miss_ex.append((i, ref))
    print("  body references covered by the enqueue log: %d, missing: %d %s" % (ok, missing, miss_ex))


KEY_TOKEN = re.compile(r"Vn|Ve|[ifbcsu]")


def parse_norm(s):
    """Parse an OwnerCensus.normKey string into a tree; None on failure."""
    pos = [0]

    def peek():
        return s[pos[0]] if pos[0] < len(s) else ""

    def expect(ch):
        if s[pos[0]:pos[0] + len(ch)] != ch:
            raise ValueError("expected %r at %d" % (ch, pos[0]))
        pos[0] += len(ch)

    def anno():
        if peek() == "?":
            pos[0] += 1
            return "?"
        expect("[")
        j = s.index("]", pos[0])
        body = s[pos[0]:j]
        pos[0] = j + 1
        return "[" + body + "]"

    def items(end):
        out = []
        if s[pos[0]:pos[0] + len(end)] == end:
            return out
        while True:
            out.append(ty())
            if peek() == ",":
                pos[0] += 1
                continue
            return out

    def ty():
        ch = peek()
        if s.startswith("Vn", pos[0]) or s.startswith("Ve", pos[0]):
            pos[0] += 2
            return ("V",)
        if ch in "ifbcsu" and ch != "":
            pos[0] += 1
            return (ch,)
        if ch == "L":
            pos[0] += 1
            expect("(")
            t = ty()
            expect(")")
            return ("L", t)
        if ch == "T":
            pos[0] += 1
            expect("(")
            ts = items(")")
            expect(")")
            return ("T", ts)
        if ch == "R":
            pos[0] += 1
            expect("{")
            fs = []
            if peek() != "}":
                while True:
                    j = s.index(":", pos[0])
                    name = s[pos[0]:j]
                    pos[0] = j + 1
                    fs.append((name, ty()))
                    if peek() == ",":
                        pos[0] += 1
                        continue
                    break
            expect("}")
            return ("R", fs)
        if ch == "C":
            j = s.index("(", pos[0])
            name = s[pos[0] + 1:j]
            pos[0] = j + 1
            ts = items(")")
            expect(")")
            return ("C", name, ts)
        if ch == "F":
            pos[0] += 1
            a = anno()
            expect("(")
            args = []
            while not s.startswith("->", pos[0]):
                args.append(ty())
                if peek() == ",":
                    pos[0] += 1
            expect("->")
            r = ty()
            expect(")")
            return ("F", a, args, r)
        raise ValueError("bad char %r at %d" % (ch, pos[0]))

    try:
        t = ty()
        if pos[0] != len(s):
            return None
        return t
    except (ValueError, IndexError):
        return None


def diff_positions(a, b, where, out):
    """Collect the kinds of position ('head', 'resultSpine', 'argSide',
    'inData') at which two parsed keys differ in an annotation."""
    if a == b:
        return
    if a[0] != b[0]:
        out.add("shape")
        return
    if a[0] == "F":
        if a[1] != b[1]:
            out.add(where)
        if len(a[2]) != len(b[2]):
            out.add("shape")
            return
        for x, y in zip(a[2], b[2]):
            diff_positions(x, y, "argSide" if where != "inData" else "inData", out)
        diff_positions(a[3], b[3], "resultSpine" if where in ("head", "resultSpine") else where, out)
    elif a[0] == "L":
        diff_positions(a[1], b[1], "inData", out)
    elif a[0] in ("T",):
        for x, y in zip(a[1], b[1]):
            diff_positions(x, y, "inData", out)
    elif a[0] == "R":
        for (n1, x), (n2, y) in zip(a[1], b[1]):
            diff_positions(x, y, "inData", out)
    elif a[0] == "C":
        for x, y in zip(a[2], b[2]):
            diff_positions(x, y, "inData", out)


def classify_key_diff(nk, canons):
    a = parse_norm(nk)
    best = None
    for cn in canons:
        b = parse_norm(cn)
        if a is None or b is None:
            continue
        out = set()
        diff_positions(a, b, "head", out)
        if best is None or len(out) < len(best):
            best = out
    if best is None:
        return "unparsed(truncated?)"
    if not best:
        return "equal?(norm)"
    return "+".join(sorted(best))


# --------------------------------------------------------------------------
# import graph and validity
# --------------------------------------------------------------------------

IMPORT_RE = re.compile(r"^import\s+([A-Z][A-Za-z0-9_.]*)", re.M)
MODULE_RE = re.compile(r"^(?:port\s+|effect\s+)?module\s+([A-Z][A-Za-z0-9_.]*)", re.M)


def package_modules(pkg_dir, prefer_src=True):
    """module name -> raw imports, parsed from a package's src/ (or from the
    directory itself)."""
    out = {}
    src = os.path.join(pkg_dir, "src")
    if not prefer_src or not os.path.isdir(src):
        src = pkg_dir
    for dp, dn, fn in os.walk(src):
        for f in fn:
            if not f.endswith(".elm"):
                continue
            try:
                text = open(os.path.join(dp, f), encoding="utf-8", errors="replace").read()
            except OSError:
                continue
            m = MODULE_RE.search(text)
            if not m:
                continue
            out[m.group(1)] = IMPORT_RE.findall(text)
    return out


def build_imports(c, eco_home=None):
    """Canonical module -> set of directly imported canonical modules.
    Returns (graph, notes)."""
    g = collections.defaultdict(set)
    notes = collections.Counter()
    root = c.root_pkg or pkg_of(c.meta.get("mainModule", ""))
    # package modules
    pkg_mods = {}                # pkg -> {raw: imports}
    provider = collections.defaultdict(list)    # raw -> [pkg]
    for pkg, (ver, d) in c.pkgs.items():
        dirs = [d]
        if eco_home:
            a, p = pkg.split("/", 1)
            dirs.append(os.path.join(eco_home, a, p, ver))
        mods = {}
        for dd in dirs:
            if dd and os.path.isdir(dd):
                mods = package_modules(dd)
                if mods:
                    break
        if not mods:
            notes["packageSourcesMissing"] += 1
        pkg_mods[pkg] = mods
        for raw in mods:
            provider[raw].append(pkg)

    def resolve(raw, from_pkg):
        if from_pkg == root and raw in c.locals:
            return root + ":" + raw
        if from_pkg in pkg_mods and raw in pkg_mods[from_pkg]:
            return from_pkg + ":" + raw
        if raw in c.foreign:
            return c.foreign[raw] + ":" + raw
        if provider.get(raw):
            return provider[raw][0] + ":" + raw
        return None

    # local modules: the details' records, completed by parsing the project's
    # source directories (the details are empty on a cold build)
    locals_ = dict((raw, deps) for raw, (deps, _p) in c.locals.items())
    if c.project and os.path.isfile(os.path.join(c.project, "elm.json")):
        try:
            ej = json.load(open(os.path.join(c.project, "elm.json"), encoding="utf-8"))
            for sd in ej.get("source-directories", []):
                for raw, imps in package_modules(os.path.join(c.project, sd), prefer_src=False).items():
                    if raw not in locals_:
                        locals_[raw] = imps
                        notes["localParsedFromSource"] += 1
        except (OSError, ValueError):
            notes["projectElmJsonUnreadable"] += 1
    c.locals = {raw: (deps, "") for raw, deps in locals_.items()} if not c.locals else c.locals
    for raw, deps in locals_.items():
        me = root + ":" + raw
        for d in list(deps) + DEFAULT_IMPORTS:
            t = resolve(d, root)
            if t and t != me:
                g[me].add(t)
            elif t is None and not d.startswith("Elm.Kernel") and d not in DEFAULT_IMPORTS:
                notes["unresolvedLocalImport"] += 1
    for pkg, mods in pkg_mods.items():
        for raw, imps in mods.items():
            me = pkg + ":" + raw
            for d in imps + DEFAULT_IMPORTS:
                if d.startswith("Elm.Kernel") or d.startswith("Eco.Kernel"):
                    continue
                t = resolve(d, pkg)
                if t and t != me:
                    g[me].add(t)
                elif t is None and d not in DEFAULT_IMPORTS:
                    notes["unresolvedPackageImport"] += 1
    return g, notes


def closures(g, mods):
    memo = {}

    def clo(m):
        if m in memo:
            return memo[m]
        seen = {m}
        stack = [m]
        while stack:
            x = stack.pop()
            for y in g.get(x, ()):
                if y not in seen:
                    seen.add(y)
                    stack.append(y)
        memo[m] = seen
        return seen

    return {m: clo(m) for m in mods}


def closure_host_homes(c):
    if c._hosts is None:
        h = collections.defaultdict(set)
        for i, s in c.specs.items():
            for mid in s.get("lh", []):
                if s["m"]:
                    h[mid].add(s["m"])
        c._hosts = h
    return c._hosts


def member_homes(c, mid):
    """Alternative home modules of a member: for a lambda, the homes of the specs
    whose bodies hold its closure (else every module whose node holds the source
    lambda); for a global/ctor/pap member, its global's module; none for kernels
    and accessors."""
    mem = c.members.get(mid)
    if not mem:
        return frozenset()
    if mem[0] == "l":
        hosts = closure_host_homes(c).get(mid)
        if hosts:
            return frozenset(hosts)
        return frozenset(c.lam_mods.get(mid) or ([mem[1]] if mem[1] else []))
    return frozenset([mem[1]]) if mem[1] else frozenset()


def required_modules(c, s):
    """(category, alternatives) pairs a spec needs from its owner's import
    closure: at least one module of each alternative set must be in it."""
    req = set()
    if s["m"]:
        req.add(("home", frozenset([s["m"]])))
    for m in s.get("km", []):
        req.add(("typeHome", frozenset([m])))
    for mid in s.get("kmid", []):
        alts = member_homes(c, mid)
        if alts:
            req.add(("memberHome", alts))
    for ref in s.get("refs", []):
        t = c.specs.get(ref)
        if t and t["m"]:
            req.add(("calleeHome", frozenset([t["m"]])))
    return req


def validity_section(c, owners, eco_home):
    section("2. OWNER VALIDITY (spec needs vs owner's transitive import closure)")
    g, notes = build_imports(c, eco_home)
    use_clo = closures(g, set(c.use))
    use_extra = collections.Counter()
    for m, ds in c.use.items():
        for d in ds:
            if pkg_of(d) == "elm/kernel":
                continue          # kernel pseudo-modules: no import, fixed leaf
            if d not in use_clo[m]:
                use_extra[(m, d)] += 1
    print("  import graph: %d modules with imports, %d edges; notes: %s" % (
        len(g), sum(len(v) for v in g.values()), dict(notes)))
    print("  TOpt use-graph edges (post pre-mono, kernels excluded) outside the import closure: %d %s" % (
        len(use_extra), sorted(use_extra)[:5]))
    if not c.locals and not c.pkgs:
        print("  (no imports file: falling back to the TOpt use graph only)")
        for m, ds in c.use.items():
            g[m].update(ds)
    allmods = set()
    for s in c.specs.values():
        if s["m"]:
            allmods.add(s["m"])
    for rule in RULES:
        for o in owners[rule].values():
            allmods |= o
    clo = closures(g, allmods)
    for rule in RULES:
        pairs = bad_pairs = 0
        cats = collections.Counter()
        offenders = collections.Counter()
        home_bad = 0
        for i, s in c.specs.items():
            need = required_modules(c, s)
            for o in owners[rule][i]:
                pairs += 1
                cl = clo.get(o, {o})
                miss = [(cat, alts) for cat, alts in need if not (alts & cl)]
                if miss:
                    bad_pairs += 1
                    if home_owned(s, rule):
                        home_bad += 1
                    for cat in set(cat for cat, _ in miss):
                        cats[cat] += 1
                    for cat, alts in miss:
                        offenders[(gkey(s) if is_global(s) else s["n"], o, cat, ",".join(sorted(alts)))] += 1
        print("  %s: (spec, owner) pairs %d, invalid %d (%s), of which home-owned %d; invalid pairs by missing kind %s" % (
            rule, pairs, bad_pairs, pct(bad_pairs, pairs), home_bad, dict(cats)))
        for (gk, o, cat, alts), k in offenders.most_common(6):
            print("      %s  owner=%s  missing %s %s" % (gk, o, cat, alts))


# --------------------------------------------------------------------------
# reachability
# --------------------------------------------------------------------------

def reachability_section(c, owners, fwd):
    section("3. PER-OWNER DISCOVERY REACHABILITY")
    main = c.meta.get("mainModule")
    prog_roots = {sp for _, sp, _ in c.roots} | set(c.seeds)
    for rule in RULES:
        o = owners[rule]
        assigned = collections.defaultdict(set)
        for i, os_ in o.items():
            for m in os_:
                assigned[m].add(i)
        unreached = 0
        unreached_ex = []
        foreign_entries = 0
        for m, specs in assigned.items():
            roots = {i for i in specs if home_owned(c.specs[i], rule) and c.specs[i]["m"] == m}
            roots |= {i for i in specs if i in prog_roots or (c.specs[i]["m"] == m and i not in fwd_inverse(c))}
            seen = set(roots)
            stack = list(roots)
            if m == main:
                stack.append(-1)
            while stack:
                x = stack.pop()
                for y in fwd.get(x, ()):
                    if y in specs and y not in seen:
                        seen.add(y)
                        stack.append(y)
            miss = specs - seen
            unreached += len(miss)
            for y in list(miss)[:2]:
                if len(unreached_ex) < 5:
                    unreached_ex.append((m, y, gkey(c.specs[y])))
        # roots a module could not seed by itself: home-owned specs whose key is not canonical
        nonderiv = sum(1 for s in c.specs.values() if home_owned(s, rule) and s["cK"] == 0)
        print("  %s: specs assigned to an owner but not reachable from its own roots: %d %s" % (rule, unreached, unreached_ex))
        print("     home-owned roots that are NOT self-derivable (key not canonical): %d" % nonderiv)


_FWD_INV = {}


def fwd_inverse(c):
    key = id(c)
    if key not in _FWD_INV:
        _FWD_INV[key] = {cc for _, cc, _, _ in c.edges}
    return _FWD_INV[key]


# --------------------------------------------------------------------------
# duplication
# --------------------------------------------------------------------------

def duplication_section(c, owners):
    section("4. DUPLICATION (variant A = per-requester copies, A+C = package pool)")
    root = c.root_pkg or pkg_of(c.meta.get("mainModule", ""))
    specs = c.specs
    live = {i for i, s in specs.items() if s.get("live")}
    print("  specs: %d registry entries, %d live in the pruned graph, %d merged away" % (
        len(specs), len(live), sum(1 for s in specs.values() if s.get("mrg", -1) >= 0)))

    def package_only(s):
        if not s["m"] or pkg_of(s["m"]) == root:
            return False
        for m in s.get("km", []):
            if pkg_of(m) == root:
                return False
        for mid in s.get("kmid", []):
            mem = c.members.get(mid)
            if mem and mem[1] and pkg_of(mem[1]) == root:
                return False
        return True

    rows = []
    for scope_name, scope in (("all", set(specs)), ("live", live)):
        for rule in RULES:
            o = owners[rule]
            base_n = len(scope)
            base_sz = sum(specs[i].get("sz", 0) for i in scope)
            base_cost = sum(c.cost.get(i, 0) for i in scope)
            a_n = sum(max(1, len(o[i])) for i in scope)
            a_sz = sum(specs[i].get("sz", 0) * max(1, len(o[i])) for i in scope)
            a_cost = sum(c.cost.get(i, 0) * max(1, len(o[i])) for i in scope)
            ac_n = ac_sz = ac_cost = 0
            for i in scope:
                k = 1 if (not home_owned(specs[i], rule) and package_only(specs[i])) else max(1, len(o[i]))
                ac_n += k
                ac_sz += specs[i].get("sz", 0) * k
                ac_cost += c.cost.get(i, 0) * k
            rows.append([scope_name, rule, base_n, a_n, pct(a_n, base_n), pct(a_sz, base_sz),
                         pct(a_cost, base_cost) if base_cost else "-",
                         ac_n, pct(ac_n, base_n), pct(ac_sz, base_sz), pct(ac_cost, base_cost) if base_cost else "-"])
    print(table(rows, ["scope", "rule", "specs", "A-copies", "A/spec", "A/nodes", "A/cost",
                       "A+C", "A+C/spec", "A+C/nodes", "A+C/cost"]))
    print("  (cost = inliner computeCost of the pruned mono graph; only live specs have one)")
    for rule in ("K",):
        o = owners[rule]
        extra = collections.Counter()
        for i in live:
            k = len(o[i])
            if k > 1:
                extra[gkey(specs[i]) if is_global(specs[i]) else specs[i]["n"]] += (k - 1) * c.cost.get(i, specs[i].get("sz", 0))
        print("  most duplicated (K, live, extra cost):")
        for g, v in extra.most_common(8):
            print("      %8d  %s" % (v, g))


# --------------------------------------------------------------------------
# settles
# --------------------------------------------------------------------------

def member_global(c, mid):
    mem = c.members.get(mid)
    if not mem:
        return None
    tag, mod, name = mem
    if tag in ("g", "G", "c"):
        return mod + "." + name
    if tag == "p":
        return mod + "." + name.split("/")[0]
    return None


def settle_section(c, owners):
    section("5. POST-DRAIN SETTLES (global vs per-owner; consumers of a link-time settle)")
    specs = c.specs
    if not c.settle:
        print("  no settle target rows (LSS off, or nothing for the settles to write)")
        return
    by_global = collections.defaultdict(set)
    for i, s in specs.items():
        if is_global(s):
            by_global[gkey(s)].add(i)
    referrers = collections.defaultdict(set)
    call_consumers = collections.defaultdict(set)    # global -> specs whose call heads name it
    for i, s in specs.items():
        for r in s.get("refs", []):
            referrers[r].add(i)
        for mid in s.get("cm", []):
            g = member_global(c, mid)
            if g:
                call_consumers[g].add(i)
    closure_hosts = collections.defaultdict(set)
    for i, s in specs.items():
        for mid in s.get("lh", []):
            closure_hosts[mid].add(i)

    # ctor-name collisions (varCtor keys cells by NAME)
    name_globals = collections.defaultdict(set)
    for i, s in specs.items():
        if s["k"] in ("ctor", "box"):
            name_globals[s["n"]].add(gkey(s))
    collisions = {n for n, gs in name_globals.items() if len(gs) > 1}
    rows_in_coll = sum(1 for s in specs.values() if s["k"] in ("ctor", "box") and s["n"] in collisions)
    print("  ctor names shared by distinct ctor globals: %d (%d ctor rows in such groups)" % (len(collisions), rows_in_coll))

    for tag in ("vc", "cr", "vl"):
        rows = [r for r in c.settle if r[0] == tag]
        print()
        print("  [%s] %s" % (tag, {"vc": "settleVarCtorRows (cells keyed by ctor NAME)",
                                    "cr": "settleCtorRows (top-heal, by ctor global)",
                                    "vl": "settleVarLambda (lambda homes by member)"}[tag]))
        sane_bad = sum(1 for r in rows if not r[3])
        wrote_rows = [r for r in rows if r[2] > 0]
        print("    target rows %d, compact-rerun vs real settle mismatches %d, rows written %d (%d positions)" % (
            len(rows), sane_bad, len(wrote_rows), sum(r[2] for r in wrote_rows)))

        def group_of(r):
            s = specs[r[1]]
            return s["n"] if tag == "vc" else gkey(s)

        table_rows = []
        for rule in ("R", "K"):
            o = owners[rule]
            pairs = differ = rows_differ = 0
            dsum = [0] * 8
            groups = collections.defaultdict(set)
            for r in rows:
                groups[group_of(r)] |= o[r[1]]
            if tag == "vc":
                # cells of all rows of a name count, not only target rows
                groups = collections.defaultdict(set)
                for i, s in specs.items():
                    if s["k"] in ("ctor", "box"):
                        groups[s["n"]] |= o[i]
            elif tag == "cr":
                groups = collections.defaultdict(set)
                for i, s in specs.items():
                    if s["k"] in ("ctor", "box"):
                        groups[gkey(s)] |= o[i]
            multi_groups = {g for g, os_ in groups.items() if len(os_) > 1}
            w_cross = w_cross_pos = 0
            for r in rows:
                own = o[r[1]]
                pairs += len(own)
                lst = r[4].get(rule, [])
                differ += len(lst)
                if lst:
                    rows_differ += 1
                for _o, d in lst:
                    for k in range(8):
                        dsum[k] += d[k]
                if tag == "vl":
                    cross = len(own) > 1 or any(
                        not set().union(*[o[h] for h in closure_hosts.get(m, ())]) <= own
                        for m in r[4].get("mids", []))
                else:
                    cross = group_of(r) in multi_groups
                if cross and r[2] > 0:
                    w_cross += 1
                    w_cross_pos += r[2]
            table_rows.append([rule, len(groups), len(multi_groups), pairs, differ, rows_differ,
                               "%d/%d" % (w_cross, len(wrote_rows)),
                               "%d/%d" % (w_cross_pos, sum(r[2] for r in wrote_rows)),
                               " ".join("%s=%d" % (DIFF_NAMES[k], dsum[k]) for k in range(8) if dsum[k])])
        print(table(table_rows, ["rule", "groups", "multiOwnerGroups", "(row,owner)", "differing",
                                 "rowsDiffering", "writtenRowsInMultiOwner", "positions", "per-owner vs global"]))

        if tag == "vc":
            gn = sum(1 for r in rows if "GN" in r[4] and any(r[4]["GN"]))
            gw = sum(r[4].get("GW", 0) for r in rows)
            gk = sum(len(r[4].get("GK", [])) for r in rows)
            gk_rows = sum(1 for r in rows if r[4].get("GK"))
            print("    keyed by ctor GLOBAL instead of name: rows whose result changes %d; positions written %d (name-keyed %d);"
                  " per-owner(K) vs global-keyed differing (row,owner) %d in %d rows" % (
                      gn, gw, sum(r[2] for r in wrote_rows), gk, gk_rows))

        # consumers of the settled rows (blast radius of a link-time settle)
        cons_all = set()
        cons_mods = collections.Counter()
        foreign_consumers = 0
        for r in wrote_rows:
            sp = r[1]
            s = specs[sp]
            g = gkey(s)
            cons = {sp} | referrers.get(sp, set()) | call_consumers.get(g, set()) | by_global.get(g, set())
            cons_all |= cons
            row_owners = owners["K"][sp]
            for x in cons:
                if not owners["K"][x] <= row_owners:
                    foreign_consumers += 1
        mods = set()
        for x in cons_all:
            mods |= owners["K"][x]
        print("    consumers of written rows (row spec, its referrers, specs whose call heads name its global,"
              " same-global siblings): %d specs in %d K-owner modules; (row, consumer) pairs with a foreign owner: %d" % (
                  len(cons_all), len(mods), foreign_consumers))


# --------------------------------------------------------------------------
# taint
# --------------------------------------------------------------------------

def taint_section(c, owners):
    section("6. NUMBER TAINT (superTable harvest) CROSS-OWNER READS")
    harvesters = collections.defaultdict(set)
    events = 0
    for sp, keys in c.harvest:
        for k in keys:
            harvesters[k].add(sp)
            events += 1
    print("  harvested keys %d, harvest events %d, kernel-license checks recorded %d (flipped %d), flex marks %d" % (
        len(harvesters), events, len(c.lic), sum(1 for _, f, _ in c.lic if f), len(c.flex)))
    for rule in ("R", "K"):
        o = owners[rule]

        def uncovered(reader, hs):
            src = set()
            for h in hs:
                src |= o.get(h, set())
            return not o.get(reader, set()) <= src

        multi = sum(1 for k, hs in harvesters.items() if len(set().union(*(o.get(h, set()) for h in hs))) > 1)
        cnt = collections.Counter()
        cross_specs = set()
        for sp, kvs, anns in c.mv:
            for k, num in kvs:
                hs = harvesters.get(k, set())
                if sp in hs or (num and k in anns):
                    cnt["local"] += 1
                elif uncovered(sp, hs):
                    cnt["crossNum" if num else "crossEco"] += 1
                    cross_specs.add(sp)
                else:
                    cnt["sameNum" if num else "sameEco"] += 1
        lic_cross = sum(1 for r, f, ks in c.lic if f and any(uncovered(r, harvesters.get(k, set())) for k in ks))
        print("  %s: keys harvested in >1 owner %d; residual occurrences %s; specs with cross-owner taint %d;"
              " license flips from cross-owner taint %d" % (rule, multi, dict(cnt), len(cross_specs), lic_cross))
    # flex marks
    for rule in ("R", "K"):
        o = owners[rule]
        foreign = sum(1 for r, m in c.flex if not o.get(m, set()) <= o.get(r, set()))
        print("  %s: flex-construction marks from a requester outside the marked spec's owners: %d" % (rule, foreign))


# --------------------------------------------------------------------------
# main
# --------------------------------------------------------------------------

def compute_all_owners(c):
    fwd, requested = forward(c)
    return {rule: compute_owners(c, rule, fwd, requested) for rule in RULES}


def analyze(c, eco_home=None):
    print("X7b owner census: %s" % json.dumps({k: v for k, v in c.meta.items() if k != "modules"}))
    fwd, requested = forward(c)
    owners = {rule: compute_owners(c, rule, fwd, requested) for rule in RULES}
    ownership_section(c, owners, fwd, requested)
    validity_section(c, owners, eco_home)
    reachability_section(c, owners, fwd)
    duplication_section(c, owners)
    settle_section(c, owners)
    taint_section(c, owners)
    return owners


# --------------------------------------------------------------------------
# self-test
# --------------------------------------------------------------------------

def synthetic(tmpdir):
    """A tiny three-module program: A (main) imports B, B imports C.
    spec 0 main (A, seed), 1 B.f non-generic canonical, 2 B.f caller-shaped
    (requested by A and by B.g), 3 C.map generic (requested by 1 and 2),
    4 C.T ctor row (home C), 5 B.g non-generic canonical requested by A,
    6 C.h home-owned requested only from B."""
    meta = {"version": "x7b-1", "mainModule": "a/p:A", "lss": 1, "maxSpecsPerGlobal": 0, "specs": 7}

    def sp(i, m, n, k, gen, aS, cK, cKs, refs, km=(), kmid=(), sz=10, cm=(), lh=(), nk=None, live=1):
        d = {"t": "s", "id": i, "m": m, "n": n, "k": k, "gen": gen, "cr": 1, "wid": 0, "aS": aS, "cK": cK,
             "cKs": cKs, "live": live, "mrg": -1, "oR": [], "oK": [], "oKs": [], "km": list(km),
             "kmid": list(kmid), "sz": sz, "refs": list(refs), "cm": list(cm), "lh": list(lh)}
        if nk is not None:
            d["nk"] = nk
        return d

    specs = [
        sp(0, "a/p:A", "main", "define", 0, 0, 1, 1, [2, 5], sz=20),
        sp(1, "a/p:B", "f", "define", 0, 0, 1, 1, [3], nk="F[g:a/p:B.f](F?(i->i)->i)"),
        sp(2, "a/p:B", "f", "define", 0, 0, 0, 0, [3], kmid=[200], nk="F[g:a/p:B.f](F[l:7](i->i)->i)"),
        sp(3, "elm/core:C", "map", "define", 1, 1, -1, -1, [], km=["elm/core:C"]),
        sp(4, "elm/core:C", "T", "ctor", 0, 0, 1, 1, []),
        sp(5, "a/p:B", "g", "define", 0, 0, 1, 1, [2, 6]),
        sp(6, "elm/core:C", "h", "define", 0, 0, 1, 1, []),
    ]
    edges = [(-1, 0, 0, 1), (0, 2, 0, 1), (0, 5, 0, 1), (5, 2, 1, 1), (2, 3, 0, 1), (1, 3, 1, 1),
             (5, 6, 0, 1), (0, 4, 0, 1)]
    lines = [json.dumps(["meta", meta])]
    # expected owners (for the compiler's fields): K: 0:A 1:B 2:{A} (requested by 0 and 5; 5 is home B) -> {A,B}
    for s in specs:
        lines.append(json.dumps(s))
    lines.append(json.dumps(["canon", "a/p:B.f", "define", 1, ["F[g:a/p:B.f](F?(i->i)->i)"]]))
    for e in edges:
        lines.append(json.dumps(["e"] + list(e)))
    lines += [json.dumps(["root", "main", 0]), json.dumps(["seed", 0]),
              json.dumps(["mem", 100, "G", "a/p:B", "f"]), json.dumps(["mem", 200, "l", "a/p:A", "7"]),
              json.dumps(["use", "a/p:A", ["a/p:B"]]),
              json.dumps(["hv", 1, [55]]), json.dumps(["mv", 2, [[55, 1]], []]),
              json.dumps(["lic", 2, 1, [55]]), json.dumps(["flex", 0, 4]),
              json.dumps(["sr", "cr", 4, 2, 1, {"R": [["a/p:A", [1, 0, 0, 0, 0, 0, 0, 0]]], "K": []}]),
              json.dumps(["cost", 0, 30]), json.dumps(["cost", 2, 12])]
    cpath = os.path.join(tmpdir, "census.jsonl")
    with open(cpath, "w") as f:
        f.write("\n".join(lines) + "\n")
    # imports: a/p:A imports B; B imports C (elm/core package with sources)
    core = os.path.join(tmpdir, "core", "src")
    os.makedirs(core, exist_ok=True)
    with open(os.path.join(core, "C.elm"), "w") as f:
        f.write("module C exposing (..)\n\nimport Basics\n")
    with open(os.path.join(core, "Basics.elm"), "w") as f:
        f.write("module Basics exposing (..)\n")
    proj = os.path.join(tmpdir, "proj")
    os.makedirs(os.path.join(proj, "src", "D"), exist_ok=True)
    with open(os.path.join(proj, "elm.json"), "w") as f:
        f.write('{"type": "application", "source-directories": ["src"]}')
    with open(os.path.join(proj, "src", "D", "E.elm"), "w") as f:
        f.write("module D.E exposing (x)\n\nimport B\nimport C\n\nx = 1\n")
    ilines = [json.dumps(["root", "a/p"]), json.dumps(["project", proj]),
              json.dumps(["local", "A", ["B"], "src/A.elm"]),
              json.dumps(["local", "B", ["C"], "src/B.elm"]),
              json.dumps(["foreign", "C", "elm/core", []]),
              json.dumps(["foreign", "Basics", "elm/core", []]),
              json.dumps(["pkg", "elm/core", "1.0.5", os.path.join(tmpdir, "core")])]
    with open(cpath + ".imports.jsonl", "w") as f:
        f.write("\n".join(ilines) + "\n")
    return cpath


def self_test():
    import io
    import tempfile
    with tempfile.TemporaryDirectory(prefix="x7b-selftest-") as td:
        cpath = synthetic(td)
        c = load(cpath)
        fwd, requested = forward(c)
        oK = compute_owners(c, "K", fwd, requested)
        oR = compute_owners(c, "R", fwd, requested)
        # K: 2 is caller-shaped -> requester-owned, requested by 0 (A) and 5 (home B)
        assert oK[0] == {"a/p:A"}, oK[0]
        assert oK[2] == {"a/p:A", "a/p:B"}, oK[2]
        assert oK[3] == {"a/p:A", "a/p:B"}, oK[3]        # via 2 (A,B) and 1 (B)
        assert oK[5] == {"a/p:B"} and oK[6] == {"elm/core:C"}
        # R: spec 2 has aS=0 -> home-owned by B under R
        assert oR[2] == {"a/p:B"}, oR[2]
        assert oR[3] == {"a/p:B"}, oR[3]
        # import graph and validity
        g, notes = build_imports(c)
        assert "elm/core:C" in g["a/p:B"], g
        assert g["a/p:D.E"] >= {"a/p:B", "elm/core:C"}, g["a/p:D.E"]
        assert notes["localParsedFromSource"] == 1, notes
        clo = closures(g, {"a/p:A", "a/p:B", "elm/core:C"})
        assert "elm/core:C" in clo["a/p:A"]
        need = required_modules(c, c.specs[2])
        assert ("memberHome", frozenset(["a/p:A"])) in need
        # spec 2 owned by B under K needs member home A, which B does not import -> invalid pair
        assert "a/p:A" not in clo["a/p:B"]
        # key-diff classifier
        assert classify_key_diff("F[g:a/p:B.f](F[l:7](i->i)->i)", ["F[g:a/p:B.f](F?(i->i)->i)"]) == "argSide"
        assert classify_key_diff("F[g:x](i->F[l:3](i->i))", ["F[g:x](i->F?(i->i))", "F?(i->F?(i->i))"]) == "resultSpine"
        assert classify_key_diff("F[g:x](L(Ca/b:M.T(F[l:1](i->i)))->i)", ["F[g:x](L(Ca/b:M.T(F?(i->i)))->i)"]) == "inData"
        assert parse_norm("R{a:i,b:L(Ca/b:M.T(i,Ve))}") is not None
        # full run prints without error
        buf = io.StringIO()
        old = sys.stdout
        sys.stdout = buf
        try:
            analyze(c)
        finally:
            sys.stdout = old
        out = buf.getvalue()
        assert "1. OWNERSHIP" in out and "6. NUMBER TAINT" in out
        assert "check: K owners recomputed offline differ from the compiler's on 7 specs" in out  # synthetic has empty oK
        assert "K: (spec, owner) pairs 9, invalid 1" in out, out
        assert "R: (spec, owner) pairs 7, invalid 1" in out
        assert "K: specs assigned to an owner but not reachable from its own roots: 0" in out
        assert "R: keys harvested in >1 owner 0; residual occurrences {'sameNum': 1}" in out
        assert "K: keys harvested in >1 owner 0; residual occurrences {'crossNum': 1}" in out
        assert "home-owned roots that are NOT self-derivable (key not canonical): 1" in out
        tsv = os.path.join(td, "per-spec.tsv")
        per_spec_tsv(c, compute_all_owners(c), tsv)
        assert len(open(tsv).read().splitlines()) == 8
    print("self-test OK")


def per_spec_tsv(c, owners, path):
    """One line per spec keyed by run-stable names (global + semantic key, see
    OwnerCensus.normKeyWith), so two dumps of the same program can be diffed even
    though SpecIds and member ids move between runs."""
    import hashlib
    rows = []
    for i, s in c.specs.items():
        g = gkey(s) if is_global(s) else s["n"]
        nk = s.get("nk", s.get("ck", ""))
        h = hashlib.sha1(nk.encode("utf-8")).hexdigest()[:16]
        rows.append([g, h, s["k"], s["gen"], s.get("live", 0), s.get("cK", -1), s.get("cKs", -1),
                     s.get("sz", 0), c.cost.get(i, "")]
                    + [",".join(sorted(owners[r][i])) for r in RULES] + [nk[:200]])
    rows.sort(key=lambda r: [str(x) for x in r])
    with open(path, "w", encoding="utf-8") as f:
        f.write("\t".join(["global", "keyHash", "kind", "gen", "live", "cK", "cKs", "size", "cost"]
                          + ["owners" + r for r in RULES] + ["key(200)"]) + "\n")
        for r in rows:
            f.write("\t".join(str(x) for x in r) + "\n")


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("census", nargs="?")
    ap.add_argument("--imports", help="imports file (default: <census>.imports.jsonl)")
    ap.add_argument("--eco-home", help="package cache root (<ECO_HOME>/<version>/packages) to find package sources")
    ap.add_argument("--per-spec", metavar="TSV", help="also write a per-spec table keyed by stable names")
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args(argv)
    if a.self_test:
        self_test()
        return 0
    if not a.census:
        ap.error("census path required")
    c = load(a.census, a.imports)
    eco_home = a.eco_home
    if eco_home is None:
        base = os.path.expanduser("~/.eco")
        if os.path.isdir(base):
            vers = sorted(d for d in os.listdir(base) if os.path.isdir(os.path.join(base, d, "packages")))
            if vers:
                eco_home = os.path.join(base, vers[-1], "packages")
    owners = analyze(c, eco_home)
    if a.per_spec:
        per_spec_tsv(c, owners, a.per_spec)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
