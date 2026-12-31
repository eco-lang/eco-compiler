#!/usr/bin/env python3
"""Reads the facts that a build leaves for the next one (names.facts, Compiler/Facts/Parts.elm), for the checks that compare them.

`load` takes the facts out of a project's caches: the content of the index, and that of each part that it names. Two builds left the same
facts when these are equal byte for byte. `difference` says where they are not.

usage: facts_files.py FOLDER            what fills the files in the caches under FOLDER
       facts_files.py FOLDER OTHER      where the facts of two folders differ; exit 0 iff they do not
"""

import hashlib
import os
import sys

PART, INDEX = 6, 7
HEADER = 112
VERSION = 7


class Reader:
    def __init__(self, data):
        self.data, self.at = data, 0
        self.spent = {}

    def u(self):
        n = shift = 0
        while True:
            b = self.data[self.at]
            self.at += 1
            n |= (b & 127) << shift
            shift += 7
            if b < 128:
                return n

    def take(self, n):
        self.at += n
        return self.data[self.at - n:self.at]

    def text(self):
        return self.take(self.u()).decode("utf-8")

    def many(self, one):
        return [one() for _ in range(self.u())]

    def numbers(self):
        return self.many(self.u)

    def row(self):
        return self.u(), self.numbers(), self.numbers(), self.numbers()

    def wide(self):
        return self.take(13).hex()

    def hash(self):
        return self.take(16).hex() if self.u() else ""

    def pair(self):
        return self.text(), self.hash()

    def item(self):
        if self.u() == 0:
            return None
        return self.stored()

    def stored(self):
        has, rows, specs = self.u(), self.numbers(), self.numbers()
        strings, lambdas = self.numbers() if has & 1 else [], self.numbers() if has & 2 else []
        return dict(rows=rows, strings=strings, specs=specs, lambdas=lambdas, vars=self.u() if has & 4 else 0, blob=self.take(self.u()).hex())

    def field(self, name, one):
        start = self.at
        value = one()
        self.spent[name] = self.spent.get(name, 0) + self.at - start
        return value


def named(tables, item):
    """An item with its links resolved to texts, so that items of two files can be compared."""
    if item is None:
        return None
    return dict(rows=[tables["row"](i) for i in item["rows"]], strings=[tables["strings"][i] for i in item["strings"]], specs=[tables["name"](i) for i in item["specs"]],
                lambdas=[tables["strings"][i] for i in item["lambdas"]], vars=item["vars"], blob=item["blob"])


def tables_of(strings, rows, names, symbols):
    known = {}

    def row(i):
        if i not in known:
            tag, nums, ss, kids = rows[i]
            known[i] = f"({tag} {' '.join(map(str, nums))} {' '.join(strings[s] for s in ss)} {' '.join(map(row, kids))})"
        return known[i]

    return dict(strings=strings, row=row, name=lambda i: symbols.get(names[i], names[i]))


def part_of(data, symbols):
    """The content of a part file as a dict from a path to a value."""
    r = Reader(data)
    assert r.u() == VERSION
    said = {}
    label = r.text()
    said["unit"] = r.hash()
    said["hoisted"] = r.u()
    strings, rows, names = r.field("strings", lambda: r.many(r.text)), r.field("rows", lambda: r.many(r.row)), r.field("names", lambda: r.many(r.wide))
    t = tables_of(strings, rows, names, symbols)

    def spec():
        symbol = r.field("symbols", r.text)
        for kind in ("source", "inline", "optimize", "closures", "emit"):
            said[f"{symbol} {kind}"] = named(t, r.field(kind, r.item))
        for kind in ("source", "inline", "optimize", "emit"):
            said[f"{symbol} offer {kind}"] = r.field("offers", r.wide)
        said[f"{symbol} slice"] = r.field("slices", r.hash)
        for kind in ("before", "inlined", "final", "stamped", "copies", "called"):
            said[f"{symbol} {kind}"] = [t["name"](i) for i in r.field("refs", r.numbers)]

    r.many(spec)

    def ask():
        other, asked, values = r.text(), r.numbers(), r.wide()
        said[f"asks {other}"] = [t["name"](i) for i in asked], values

    r.field("asks", lambda: r.many(ask))
    said["through"] = [t["name"](i) for i in r.field("asks", r.numbers)]
    for kind in ("layouts", "layoutsHash", "erasures", "tested"):
        said[kind] = r.field(kind, r.wide) if kind == "layoutsHash" else [t["row"](i) for i in r.field(kind, r.numbers)]
    said["members"] = r.field("members", lambda: r.many(lambda: (t["row"](r.u()), strings[r.u()])))
    assert r.at == len(data)
    return label, said, r.spent


def index_of(data, symbols):
    r = Reader(data)
    assert r.u() == VERSION
    said = {"state": r.hash(), "definitions": r.hash()}
    strings, rows, names = r.field("strings", lambda: r.many(r.text)), r.field("rows", lambda: r.many(r.row)), r.field("names", lambda: r.many(r.wide))
    t = tables_of(strings, rows, names, symbols)
    parts = []

    def part():
        label, file, unit, sections, count, asks = r.text(), r.hash(), r.hash(), r.many(r.pair), r.u(), r.numbers()
        parts.append((label, file))
        said[f"part {label}"] = file, unit, sections, count, asks

    r.field("parts", lambda: r.many(part))
    said["buckets"] = r.field("buckets", lambda: r.many(lambda: (r.text(), r.u())))
    count = [0]

    def spec():
        name = t["name"](count[0])
        count[0] += 1
        home, short, flags = r.field("globals", lambda: (strings[r.u()], strings[r.u()], r.u()))
        assert flags < 128
        said[f"{name} global"] = home, short, flags & ~88, r.field("globals", r.u), r.field("globals", r.u)
        said[f"{name} decided"] = r.field("decided", r.wide) if flags & 8 else None
        for kind in ("adds", "graph", "chain"):
            said[f"{name} {kind}"] = named(t, r.field(kind, r.item))
        said[f"{name} madeAs"] = named(t, r.field("madeAs", r.stored)) if flags & 64 else None
        said[f"{name} refs"] = [t["name"](i) for i in r.field("refs", r.numbers)]
        said[f"{name} needs"] = [t["name"](i) for i in r.field("refs", r.numbers)] if flags & 16 else []
        more = r.field("edges", lambda: r.take(1)[0])
        assert more < 4
        said[f"{name} edges"] = [t["name"](i) for i in r.field("edges", r.numbers)] if more & 1 else None
        said[f"{name} holds"] = r.field("holds", lambda: r.many(lambda: (r.u() << 26) + r.u())) if more & 2 else []

    r.many(spec)

    said["blocked"] = r.field("blocked", lambda: r.many(lambda: (r.u() << 26) + r.u()))
    said["homeTypes"] = r.field("homeTypes", lambda: r.many(lambda: (r.text(), r.wide())))
    said["roots"] = [t["name"](i) for i in r.numbers()]
    said["readers"] = r.hash()
    said["erased"] = [t["row"](i) for i in r.field("forms", r.numbers)]
    for kind in ("nullable", "tagged"):
        said[kind] = [(t["row"](i), form) for i, form in r.field("forms", lambda: r.many(lambda: (r.u(), r.text())))]
    assert r.at == len(data)
    return said, parts, r.spent


def entries(folder):
    """kind -> list of (key, content) of the facts in the caches under `folder`."""
    found = {PART: {}, INDEX: {}}
    for where, _, names in os.walk(folder):
        for name in names:
            if name.endswith(".ecuk"):
                with open(os.path.join(where, name), "rb") as f:
                    header = f.read(HEADER)
                    kind = int.from_bytes(header[8:12], "little")
                    if header[:4] == b"ECUK" and kind in found:
                        found[kind][name[:-5]] = f.read()
    return found


def load(folder):
    """The facts in the caches under `folder`, or None unless there is one index and every part that it names. {"": the index, label: a part}

    The hash of the definitions file is left out of the index. That file holds the hash of each module's typed graph as it was when the
    module was last computed, so it is not that of a clean build after an edit that only moves code (Builder.Generate.countedArtefacts)."""
    found = entries(os.path.join(folder, "eco-stuff"))
    if len(found[INDEX]) != 1:
        return None
    index = next(iter(found[INDEX].values()))
    said, parts, _ = index_of(index, {})
    if not all(file in found[PART] for file in [said["readers"]] + [file for _, file in parts]):
        return None
    at = 1 + 17 + 1
    index = index[:at] + bytes(16) + index[at + 16:]
    return {"": index, **{label: found[PART][file] for label, file in parts}}


def symbols_in(facts):
    """name -> symbol, of the specializations of all parts. Read from the parts themselves, whose own names come first."""
    symbols = {}
    for label, data in facts.items():
        if label:
            r = Reader(data)
            r.u(), r.text(), r.hash(), r.u(), r.many(r.text), r.many(r.row)
            names, count = r.many(r.wide), r.u()
            _ = count
            own = []

            def spec():
                own.append(r.text())
                for _ in range(5):
                    r.item()
                r.take(52), r.hash()
                for _ in range(6):
                    r.numbers()

            for _ in range(count):
                spec()
            symbols.update(zip(names, own))
    return symbols


def difference(a, b, most=8):
    """Where two results of `load` differ, in words, or None."""
    if a is None or b is None:
        return "a build did not leave an index with all of its parts"
    if a == b:
        return None
    symbols = {**symbols_in(a), **symbols_in(b)}
    said = []
    for label in sorted(set(a) | set(b), key=lambda label: (label == "", label)):
        if a.get(label) == b.get(label):
            continue
        if label not in a or label not in b:
            said.append(f"part {label} is only in the {'second' if label not in a else 'first'}")
            continue
        x, y = [index_of(d[label], symbols)[0] if label == "" else part_of(d[label], symbols)[1] for d in (a, b)]
        keys = [k for k in list(x) + [k for k in y if k not in x] if x.get(k) != y.get(k)]
        where = label or "the index"
        if not keys:
            said.append(f"{where}: the same content in another order")
        for k in keys[:3]:
            u, v = str(x.get(k)), str(y.get(k))
            at = next((i for i, (p, q) in enumerate(zip(u, v)) if p != q), min(len(u), len(v)))
            said.append(f"{where}: {k}: ...{u[max(0, at - 60):at + 60]}... against ...{v[max(0, at - 60):at + 60]}...")
    return f"{len(said)} differences: " + "\n    ".join(said[:most])


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    found = [load(d) for d in sys.argv[1:]]
    if len(found) == 2:
        said = difference(*found)
        print(said or "the same facts")
        sys.exit(1 if said else 0)
    facts = found[0]
    if facts is None:
        sys.exit("no facts")
    print(f"index {len(facts[''])} bytes, {len(facts) - 1} parts of {sum(map(len, facts.values())) - len(facts[''])} bytes, hash {hashlib.md5(b''.join(facts[k] for k in sorted(facts))).hexdigest()[:12]}")
    print("index:", dict(sorted(index_of(facts[""], {})[2].items(), key=lambda kv: -kv[1])))
    total = {}
    for label, data in facts.items():
        if label:
            for kind, n in part_of(data, {})[2].items():
                total[kind] = total.get(kind, 0) + n
    print("parts:", dict(sorted(total.items(), key=lambda kv: -kv[1])))


if __name__ == "__main__":
    main()
