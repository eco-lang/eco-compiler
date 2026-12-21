"""Stratum 0: per-module base facts extracted from Elm source.

This is a source-level stand-in for the facts the real compiler holds after type checking.
It works on top-level definitions rather than monomorphic specs, and resolves references
syntactically (imports, aliases, exposing lists). Local variables that shadow a top-level
name are taken as references to it, so reference edges are a conservative superset.

Every fact produced here is a pure function of one module's source text plus the export
tables of the modules it imports, so it can be cached per module by source hash, as
`.eci`/`.ecot` are today.
"""

import hashlib
import re

# Elm's implicit imports (qualified access only; Basics' unqualified names never allocate).
DEFAULT_IMPORTS = ["Basics", "List", "Maybe", "Result", "String", "Char", "Tuple", "Debug",
                   "Platform", "Platform.Cmd", "Platform.Sub"]

# External (package) modules whose functions never allocate in this model.
NONALLOC_EXT_MODULES = {"Basics", "Bitwise", "Char"}

_TOKEN = re.compile(r"\"\w*\"|'C'|[A-Z]\w*(?:\.[A-Z]\w*)*(?:\.[a-z_]\w*)?|[a-z_]\w*|\d+(?:\.\d+)?|::|\+\+|==|/=|[^\s\w]")


def h(text):
    return hashlib.sha256(text.encode()).hexdigest()[:16]


def strip_comments_and_strings(src):
    """Blank out comments, string and char literals, keeping newlines and columns.
    String literals become `"S"`, so a literal change is still a body change."""
    out = []
    i, n = 0, len(src)
    depth = 0
    while i < n:
        c = src[i]
        if depth:
            if src.startswith("{-", i):
                depth += 1
                out.append("  ")
                i += 2
            elif src.startswith("-}", i):
                depth -= 1
                out.append("  ")
                i += 2
            else:
                out.append("\n" if c == "\n" else " ")
                i += 1
        elif src.startswith("{-", i):
            depth = 1
            out.append("  ")
            i += 2
        elif src.startswith("--", i):
            j = src.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
        elif src.startswith('"""', i):
            j = src.find('"""', i + 3)
            j = n if j < 0 else j + 3
            body = src[i:j]
            out.append('"' + h(body)[:6] + '"' + "".join("\n" if ch == "\n" else "" for ch in body))
            i = j
        elif c == '"':
            j = i + 1
            while j < n and src[j] != '"':
                j += 2 if src[j] == "\\" else 1
            body = src[i:j + 1]
            out.append('"' + h(body)[:6] + '"')
            i = j + 1
        elif c == "'" and i + 1 < n:
            m = re.match(r"'(\\.[^']*|[^'])'", src[i:])
            if m:
                out.append("'C'")
                i += len(m.group(0))
            else:
                out.append(c)
                i += 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def _paren_items(text):
    """Top-level comma-separated items inside the first (...) of text."""
    start = text.find("(")
    if start < 0:
        return []
    depth, items, cur = 0, [], []
    for ch in text[start:]:
        if ch == "(":
            depth += 1
            if depth == 1:
                continue
        elif ch == ")":
            depth -= 1
            if depth == 0:
                break
        if ch == "," and depth == 1:
            items.append("".join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    items.append("".join(cur).strip())
    return [i for i in items if i]


def split_decls(clean):
    """Split comment-free source into column-0 declarations: list of (first_line, text)."""
    decls, cur = [], None
    for line in clean.split("\n"):
        if line and not line[0].isspace():
            if cur:
                decls.append(cur)
            cur = [line]
        elif cur is not None:
            cur.append(line)
    if cur:
        decls.append(cur)
    return [(d[0], "\n".join(d)) for d in decls]


class ModuleFacts:
    """The parsed, unresolved content of one module."""

    def __init__(self, path, src):
        self.src_hash = h(src)
        clean = strip_comments_and_strings(src)
        self.name = None
        self.exposing = []            # raw items
        self.imports = []             # (module, alias, [exposing items])
        self.defs = {}                # name -> {"kind","body_tokens","sig","order"}
        self.ctors = {}               # ctor name -> type name
        order = 0
        for first, text in split_decls(clean):
            toks = first.split()
            if toks[0] in ("module", "port", "effect") and "module" in toks[:3]:
                m = re.search(r"module\s+([\w.]+)", text)
                self.name = m.group(1)
                ex = text[text.find("exposing"):]
                self.exposing = _paren_items(ex)
            elif toks[0] == "import":
                m = re.match(r"import\s+([\w.]+)(?:\s+as\s+(\w+))?", " ".join(text.split()))
                ex = text[text.find("exposing"):] if "exposing" in text else ""
                self.imports.append((m.group(1), m.group(2) or m.group(1), _paren_items(ex) if ex else []))
            elif toks[0] == "type":
                toks = text.split()
                is_alias = len(toks) > 1 and toks[1] == "alias"
                tname = toks[2] if is_alias else toks[1]
                norm = " ".join(text.split())
                self.defs[tname] = {"kind": "alias" if is_alias else "type", "body": norm, "sig": norm, "order": order}
                if not is_alias and "=" in norm:
                    for alt in norm.split("=", 1)[1].split("|"):
                        parts = alt.split()
                        if parts:
                            self.ctors[parts[0]] = tname
                order += 1
            elif toks[0] in ("infix",):
                continue
            elif re.match(r"[a-z_]\w*$", toks[0]) or re.match(r"[a-z_]\w*\s*:", first):
                name = re.match(r"[a-z_]\w*", first).group(0)
                d = self.defs.setdefault(name, {"kind": "value", "body": "", "sig": "", "order": order})
                if d["kind"] != "value":
                    continue
                if re.match(r"[a-z_]\w*\s*:", first) and not re.match(r"[a-z_]\w*\s*:\s*=", first):
                    d["sig"] = " ".join(text.split(":", 1)[1].split())
                else:
                    d["body"] = text
                    order += 1
                d["order"] = min(d["order"], order)
        for d in self.defs.values():
            d["tokens"] = _TOKEN.findall(d["body"]) if d["kind"] == "value" else []

    def exports(self):
        """Names this module exposes: values, types, and constructors of Type(..)."""
        if any(i == ".." for i in self.exposing):
            return set(self.defs) | set(self.ctors)
        out = set()
        for item in self.exposing:
            base = item.split("(")[0].strip()
            out.add(base)
            if item.endswith("(..)"):
                out |= {c for c, t in self.ctors.items() if t == base}
        return out


_LOCAL_FN = re.compile(r"^(\s+)([a-z]\w*)\s+[a-z_(][^=]*=$")


def local_tails(body):
    """Let-bound local functions that call themselves: the candidates for `_tail_` functions.
    Returns their names in source order (a name can repeat)."""
    lines = body.split("\n")
    out = []
    for i, line in enumerate(lines[1:], 1):
        line = line.rstrip()
        if not line.endswith("=") or line[-2:-1] in ("=", "/", "<", ">"):
            continue
        m = _LOCAL_FN.match(line)
        if not m or "->" in line:
            continue
        indent, name = len(m.group(1)), m.group(2)
        for later in lines[i + 1:]:
            if later.strip() and len(later) - len(later.lstrip()) <= indent:
                break
            if re.search(r"(?<![\w.])" + name + r"(?!\w)", later):
                out.append(name)
                break
    return out


def sig_info(sig):
    """(generic?, [type names]) of an annotation. Record field labels are not type variables."""
    no_fields = re.sub(r"[a-z_]\w*\s*:", " ", sig)
    tyvars = [t for t in re.findall(r"(?<![\w.])[a-z]\w*", no_fields)]
    types = re.findall(r"[A-Z]\w*(?:\.[A-Z]\w*)*", sig)
    return bool(tyvars), types


def resolve(mods):
    """Resolve every module's references. `mods`: module name -> ModuleFacts.

    Returns per module a dict:
      defs:      [(name, kind, body_hash, sig_hash, size, alloc_seed, exposed, order,
                   lambdas, tails, generic, types, uses_eq)]
                 lambdas = number of source lambdas; tails = let-bound self-recursive local
                 functions; generic = the annotation has type variables; types = project types
                 the definition names (annotation or constructors)
      refs:      [(caller, callee_key, ordinal)]   ordinal = position in caller's token stream
      interface: hash of the exposed defs' signatures and exposed types
    """
    exports = {m: f.exports() for m, f in mods.items()}
    all_types = {m + "." + n for m, f in mods.items() for n, d in f.defs.items() if d["kind"] != "value"}
    result = {}
    for mname, f in mods.items():
        qual = {m: m for m in DEFAULT_IMPORTS}   # alias or full name -> module
        unqual = {}   # name -> module
        for imod, alias, ex in f.imports:
            qual[alias] = imod
            qual[imod] = imod
            if imod in mods:
                if ".." in ex:
                    for n in exports[imod]:
                        unqual.setdefault(n, imod)
                for item in ex:
                    base = item.split("(")[0].strip()
                    unqual.setdefault(base, imod)
                    if item.endswith("(..)"):
                        for c, t in mods[imod].ctors.items():
                            if t == base:
                                unqual.setdefault(c, imod)
            else:
                for item in ex:
                    if item != "..":
                        unqual.setdefault(item.split("(")[0].strip(), imod)

        def key_of(mod, name):
            if mod in mods:
                mf = mods[mod]
                if name in mf.ctors:
                    return mod + "." + mf.ctors[name]
                if name in mf.defs:
                    return mod + "." + name
                return None
            return "ext:" + mod + "." + name

        exposed = f.exports()
        defs, refs = [], []
        for name, d in f.defs.items():
            body_hash = h(" ".join(d["tokens"])) if d["kind"] == "value" else h(d["body"])
            seen = set()
            alloc = False
            prev = ""
            for i, t in enumerate(d["tokens"][1:], 1):
                k = None
                if t in ("\\", "[", "{", "::", "++"):
                    alloc = True
                if prev == ".":                       # record field access
                    prev = t
                    continue
                if "." in t:
                    mod, nm = t.rsplit(".", 1)
                    if mod in qual:
                        k = key_of(qual[mod], nm)
                elif t[0].isalpha() or t[0] == "_":
                    if t in f.defs and t != name:
                        k = mname + "." + t
                    elif t in f.ctors:
                        k = mname + "." + f.ctors[t]
                    elif t in unqual:
                        k = key_of(unqual[t], t)
                prev = t
                if k and k != mname + "." + name and k not in seen:
                    seen.add(k)
                    refs.append((mname + "." + name, k, i))
                    if k.startswith("ext:") and k[4:].rsplit(".", 1)[0] not in NONALLOC_EXT_MODULES:
                        alloc = True
            generic, tnames = sig_info(d["sig"]) if d["kind"] == "value" else (False, [])
            types = set()
            for t in tnames:
                if "." in t:
                    mod, nm = t.rsplit(".", 1)
                    k = key_of(qual[mod], nm) if mod in qual else None
                elif t in f.defs:
                    k = mname + "." + t
                else:
                    k = key_of(unqual[t], t) if t in unqual else None
                if k and not k.startswith("ext:"):
                    types.add(k)
            types |= {k for k in seen if k in all_types}
            defs.append((name, d["kind"], body_hash, h(d["sig"]), len(d["tokens"]), int(alloc),
                         int(name in exposed), d["order"], d["tokens"].count("\\"),
                         " ".join(local_tails(d["body"])) if d["kind"] == "value" else "",
                         int(generic), " ".join(sorted(types)),
                         int("==" in d["tokens"] or "/=" in d["tokens"])))
        iface = h("|".join(sorted(f"{n}:{d['kind']}:{d['sig']}" for n, d in f.defs.items() if n in exposed)))
        result[mname] = {"defs": defs, "refs": refs, "interface": iface,
                         "imports": sorted({i[0] for i in f.imports if i[0] in mods})}
    return result
