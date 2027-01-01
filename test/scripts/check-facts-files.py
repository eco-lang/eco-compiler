#!/usr/bin/env python3
"""The facts that a build leaves for the next one (names.facts, Compiler/Facts), with their files damaged, gone, or written by two builds at once.

A small program (test/incremental/small/random-1000) is built with `names.facts` set to `verify`. Such a build first looks at the facts of the
build before it, and prints `FACTS last=ok` when a build could use them all, or else why not. At its end it reads what it wrote
and generates the program again from it.

  names    the index names the state file and the definitions file of the monomorphizer that are in the caches, each by the hash of its content: after a
           first build, after an edit for which the build leaves work out, after one that ends at check 2 and writes new files, and after one that
           ends at check 1. That one leaves both files and the index as they were, also where a clean build of its source has another definitions file
           (an edit that only moves code: the file has the hash of each module's typed graph as it was when the module was last computed). So
           the file that is there is the right one, and the next edit still leaves work out. The same is looked at after every build of `damage`,
           `failed`, `older` and `at once`. Nothing else compares the hash of the definitions file (facts_files.load sets it to zero).
  damage   a part or the index is removed, emptied, cut short, made longer, changed by one bit, or replaced by another good file, or the
           index names a part that is gone. The next build finds that, writes the output of a clean build, and leaves the facts of a clean build. The build
           after it can use them.
  failed   a build that stops with an error changes no file of the facts.
  off      with the setting off, no file and no line of the facts. With `skip` the first build with caches leaves the facts and says that it had none
           to go on from.
  older    a build of another program leaves no facts, because the setting is off or a file cannot be written, and the next one ends early after
           it has written a new state file. The facts of the program before are still there, and no build takes them for those of the last one: that build removes them.
           When every build left facts, the build after the one that ended early can use them.
  at once  two builds of one folder run at the same time, of two states of the source and started a little apart. Each writes the output of a clean
           build of one of the two. What they leave is no facts, or the whole facts of one of the two, and the next build is right.
  at once, held   a build with `verify` or `partial` is stopped right after it has put its index in the store, another build of another state of the
           source runs from start to end, and the first goes on. It finds the index of the other where its own was, says so (`another-index`),
           compares nothing with it, and ends with the output of a clean build, as the other does and the build after them.
  at once with skip   the same with `names.facts` at `skip`, where a build makes only the parts that an edit concerns and takes the rest from the
           caches. Each of the two ends and writes the output of a clean build of one of the two states, and so do the three builds
           after them: of the first state, of the second, and of a third.
  damage with skip   a file of the caches is removed, emptied, cut in half, changed by one bit, or replaced by another file of its kind, before
           a build with `skip` of a program with an edit. The build writes the output of a clean build. It says that it left work out, or
           why it made everything, in a word of the one list (CGEN_133) that is about a file. It leaves the facts of a clean build, with one
           exception: a build that leaves work out looks at the file of a part when it reads or writes it, so a damaged file of a part that it
           needs nothing of stays, and the index goes on naming it. Then the facts are those of a clean build once that one file is put back. The
           build after it, of a third state, is right too. Two files of each kind are taken and four of the parts, or every file with
           --every-file (about 15 minutes).
  damage, sealed   the file of a part with a count or a position in it changed, and then sealed again: it has the hash that names it and the
           index names it, so the store takes it, and only the reader of the file can find the damage (Compiler/Facts/UnitFile.elm). Each
           word of the head, a field of every record of the directory, entries of the two position tables, the count of a list of every
           function and of each list of the tail, and two names exchanged. Then a build with `skip` of a program with an edit. It ends,
           writes the output of a clean build, says that it left work out or why it made everything, in a word of the one list, and runs
           under a limit of 2 GiB of memory. When it made everything it leaves the facts of a clean build. A build that leaves work out reads of a
           file only what it needs, so damage in what it does not need stays. Three of the parts that the build reads are taken, or every
           one with --every-file. (The hash is written again here, facts_files.hash128, and is first compared with that of every entry.)
  damage, sealed index   the same for the index (Compiler/Facts/IndexFile.elm): each word of the directory of the head and of the directories of
           two segments, every count, ends and numbers of the lists, flags, and names exchanged, sealed again. Every build reads the head and
           opens every segment, so every one of these builds must say why it made everything, in a word of the one list; it writes the
           output of a clean build, leaves the facts of a clean build, and runs under the same limit of memory.

usage: check-facts-files.py --eco ECO --out DIR [--only CHECK] [--every-file]     DIR is under a build tree or the temp dir; exit 0 iff all is as described
"""

import argparse
import hashlib
import json
import os
import re
import shlex
import shutil
import signal
import struct
import subprocess
import sys
import threading
import time

import facts_files
import facts_reasons
import small_edits_common as common

CASE = "random-1000"
OFF = {"names": {"facts": "off"}}
# The value that leaves work out, with no limit on how much of the program an edit may reach. Every part that tests it sets it: the compiler's default
# is not relied on.
SKIP = {"names": {"facts": "skip", "factsMost": 0}}
OLDER_CASE = "end-then-edit"
SOLVER_FILE = 2  # the kind of the entries of the store for the files of the monomorphizer (Builder/Generate.elm: entryKey, definitionsKey)
SMALL = os.path.join(common.ROOT, "test", "incremental", "small")


def read(path):
    with open(path, "rb") as f:
        return f.read()


def write(path, data):
    with open(path, "wb") as f:
        f.write(data)


def files_of(folder, kind):
    """The files of the facts of one kind (facts_files.PART or INDEX) in the caches of `folder`, the largest first."""
    found = []
    for where, _, names in os.walk(os.path.join(folder, "eco-stuff")):
        for name in names:
            path = os.path.join(where, name)
            if name.endswith(".ecuk"):
                header = read(path)[:12]
                if header[:4] == b"ECUK" and int.from_bytes(header[8:12], "little") == kind:
                    found.append(path)
    return sorted(found, key=lambda p: (-os.path.getsize(p), p))


def kept_from_writing(folders):
    """The words to start a command under so that it cannot write into these folders, for a process that the mode of a folder does not stop: root,
    and the root of a user namespace (`unshare -r`). The command gets a mount namespace of its own in which each folder is a read-only mount."""
    mounts = "".join(f"mount --bind {shlex.quote(d)} {shlex.quote(d)} && mount -o remount,ro,bind {shlex.quote(d)} {shlex.quote(d)} && " for d in sorted(folders))
    return ["unshare", "-m", "sh", "-c", mounts + 'exec "$@"', "sh"]


def flip(data, at):
    return data[:at] + bytes([data[at] ^ 4]) + data[at + 1:]


# The reasons for making everything that a file of the caches can be the cause of (stored-facts.md, "The build that leaves work out"; CGEN_133).
FILE_REASONS = {"no-index", "damaged-index", "no-part", "damaged-part", "wrong-part", "other-state-file",
                "other-definitions-file", "no-state-file", "damaged-state-file", "unit-gone", "no-unit-cache"}


# The words of the head of the file of a part, in their order (Compiler/Facts/UnitFile.elm).
HEAD_WORDS = ("format", "functions", "names", "strings", "type rows", "hoisted", "label", "flags", "unit key 1", "unit key 2", "unit key 3", "unit key 4", "tail")
# The most memory that a build of the small program may have in `damage_sealed`, in MiB (`ulimit -d`). A clean build holds less than 500.
MOST_MEMORY = 2048


def sealed_damages(data):
    """What `damage_sealed` does to the file of a part: [(what, the changed bytes)]. Each changes counts or positions and nothing else, and the
    file keeps its length."""
    part = facts_files.Part(data)
    where = part.where

    def get(at):
        return int.from_bytes(data[at:at + 4], "little")

    def words(changes):
        changed = bytearray(data)
        for at, value in changes:
            changed[at:at + 4] = struct.pack("<I", value & 0xFFFFFFFF)
        return bytes(changed)

    def counts(places):
        """The first byte of each of these counts made another one. A count is a number of 7 bits a byte."""
        changed = bytearray(data)
        for at in places:
            changed[at] = changed[at] - 1 if changed[at] in (127, 255) else changed[at] + 1
        return bytes(changed)

    found = [(f"head, {name} + 1", words([(4 * i, get(4 * i) + 1)])) for i, name in enumerate(HEAD_WORDS)]
    found += [(f"head, {name} as 2^32 - 1", words([(4 * i, 0xFFFFFFFF)])) for i, name in enumerate(HEAD_WORDS) if name in ("functions", "names", "strings", "type rows", "tail")]
    records, strings, rows = where["records"], len(part.strings) + 1 + len(part.specs), len(part.rows)
    if records:
        found.append(("directory, the symbol of every function + 1", words([(record, get(record) + 1) for record in records])))
        found.append(("directory, the place of the lists of every function + 1", words([(record + 108, get(record + 108) + 1) for record in records])))
        found.append(("directory, the place of every row + 1", words([(record + 76 + 4 * k, place + 1) for record, places in zip(records, where["places"]) for k, place in enumerate(places) if place])))
        found.append(("directory, no place for any row", words([(record + 76 + 4 * k, 0) for record in records for k in range(8)])))
        found.append(("an area, the count of the first list of every function", counts([lists[0] for lists in where["lists"]])))
        found.append(("an area, the count of the last list of every function", counts([lists[5] for lists in where["lists"]])))
    found.append(("string positions, the first + 1", words([(where["strings"], get(where["strings"]) + 1)])))
    found.append(("string positions, every one between the ends as 2^32 - 1", words([(where["strings"] + 4 * i, 0xFFFFFFFF) for i in range(1, strings)])))
    found.append(("type row positions, the last + 1", words([(where["rows"] + 4 * rows, get(where["rows"] + 4 * rows) + 1)])))
    if rows > 1:
        found.append(("type row positions, every one between the ends as 2^32 - 1", words([(where["rows"] + 4 * i, 0xFFFFFFFF) for i in range(1, rows)])))
        found.append(("type row positions, every one between the ends + 1", words([(where["rows"] + 4 * i, get(where["rows"] + 4 * i) + 1) for i in range(1, rows)])))
    found += [(f"the tail, the count of {name}", counts([at])) for name, at in where["tail lists"].items()]
    if len(records) > 1:
        a, b = (where["names"] + 13 * i for i in (0, 1))
        found.append(("names, the first two exchanged", data[:a] + data[b:b + 13] + data[a:a + 13] + data[b + 13:]))
    return [(what, changed) for what, changed in found if changed != data]


HEAD_NAMES = ("counts", "files", "labelA", "labelB", "segEnd", "specCount", "unitFlags", "fileHash", "unitKey", "segHash", "globals", "typeKeyA", "typeKeyB",
              "typeSaidA", "typeSaidB", "layoutKeyA", "layoutKeyB", "layoutSaidA", "layoutSaidB", "memberHash", "memberOrigin", "originEnd", "originBytes",
              "erasedKeyA", "erasedKeyB", "erasedSaidA", "erasedSaidB", "erasedHas", "forms")
HEAD_COUNTS = ("units", "functions", "types", "layouts", "members", "origins", "erased types")
GRAPH_NAMES = ("counts", "meta", "readA", "readB", "nameA", "nameB", "sortedA", "sortedAt", "foreignAsk", "flags", "arity", "shows", "home", "name", "textEnd",
               "textBytes", "refsEnd", "refs", "needsEnd", "needs", "edgesEnd", "edges", "holdsEnd", "holds", "callsEnd", "calls", "chainEnd", "chainNames",
               "decidedA", "decidedB", "askTypesA", "askTypesB", "askLayoutsA", "askLayoutsB", "askMembers", "fitMember", "fitA", "fitB", "madeEnd", "madeBytes",
               "madeStringEnd", "madeStringBytes", "madeRowEnd", "madeRowBytes")
GRAPH_COUNTS = ("own", "foreign", "reads", "texts", "decided", "made", "made strings", "made rows", "lost", "fits")
ROW_NAMES = ("stringEnd", "stringBytes", "rowEnd", "rowBytes", "addsEnd", "addsBytes", "graphEnd", "graphBytes", "chainEnd", "chainBytes")


def sealed_index_damages(data):
    """What `damage_sealed_index` does to the index: [(what, the changed bytes)]. Each changes words of a directory, counts, ends, or numbers that
    point into another column, and nothing else, and the file keeps its length. Every damage is one that the reader of the index must find
    (Compiler/Facts/IndexFile.elm): none leaves an index that says something else and is whole."""
    Columns = facts_files.Columns
    head_sections, graph_sections, row_sections = facts_files.HEAD_SECTIONS, facts_files.GRAPH_SECTIONS, facts_files.ROW_SECTIONS

    def get(at):
        return struct.unpack_from("<I", data, at)[0]

    def words(changes):
        changed = bytearray(data)
        for at, value in changes:
            changed[at:at + 4] = struct.pack("<I", value & 0xFFFFFFFF)
        return bytes(changed)

    def swapped(a, b, width):
        changed = bytearray(data)
        changed[a:a + width], changed[b:b + width] = data[b:b + width], data[a:a + width]
        return bytes(changed)

    def byte(at, value):
        changed = bytearray(data)
        changed[at] = value
        return bytes(changed)

    found = [("format + 1", words([(4, get(4) + 1)])), ("magic + 1", words([(0, get(0) + 1)]))]
    h = Columns(data, 8, head_sections, 0, len(data), "the head")
    for i, name in enumerate(HEAD_NAMES):
        found.append((f"head directory, the end of {name} + 1", words([(8 + 4 * i, get(8 + 4 * i) + 1)])))
        found.append((f"head directory, the end of {name} as 2^32 - 1", words([(8 + 4 * i, 0xFFFFFFFF)])))
    counts_at = h.spans[0][0]
    for i, name in enumerate(HEAD_COUNTS):
        found.append((f"head, the count of {name} + 1", words([(counts_at + 4 * i, get(counts_at + 4 * i) + 1)])))
        found.append((f"head, the count of {name} as 2^32 - 1", words([(counts_at + 4 * i, 0xFFFFFFFF)])))
    units, functions, types, layouts, members, origins, erased = struct.unpack_from("<7I", data, counts_at)
    seg_end, spec_count = h.spans[4][0], h.spans[5][0]
    if units:
        found.append(("head, the end of the first segment + 1", words([(seg_end, get(seg_end) + 1)])))
        found.append(("head, the end of the last segment + 1", words([(seg_end + 4 * (units - 1), get(seg_end + 4 * (units - 1)) + 1)])))
        found.append(("head, the end of every segment as 2^32 - 1", words([(seg_end + 4 * i, 0xFFFFFFFF) for i in range(units)])))
        found.append(("head, the functions of the first part + 1", words([(spec_count, get(spec_count) + 1)])))
        found.append(("head, the label of the first part, lane A + 1", data[:h.spans[2][0]] + struct.pack("<d", struct.unpack_from("<d", data, h.spans[2][0])[0] + 1) + data[h.spans[2][0] + 8:]))
        found.append(("head, the flag of the first part as 2", byte(h.spans[6][0], 2)))
    if units > 1:
        found.append(("head, the ends of the first two segments exchanged", swapped(seg_end, seg_end + 4, 4)))
        found.append(("head, the functions of the first two parts exchanged", swapped(spec_count, spec_count + 4, 4)))
        found.append(("head, the labels of the first two parts exchanged", swapped(h.spans[2][0], h.spans[2][0] + 8, 8)))
    if members:
        found.append(("head, what the first member stands for as 2^32 - 1", words([(h.spans[20][0], 0xFFFFFFFF)])))
        found.append(("head, what every member stands for + the count of origins", words([(h.spans[20][0] + 4 * i, get(h.spans[20][0] + 4 * i) + origins) for i in range(members)])))
    if origins:
        found.append(("head, the end of the last origin + 1", words([(h.spans[21][0] + 4 * (origins - 1), get(h.spans[21][0] + 4 * (origins - 1)) + 1)])))
        found.append(("head, the end of every origin as 2^32 - 1", words([(h.spans[21][0] + 4 * i, 0xFFFFFFFF) for i in range(origins)])))
    if erased:
        found.append(("head, the flag of the first erased type as 2", byte(h.spans[27][0], 2)))
    found.append(("head, the files: the first flag as 2", byte(h.spans[1][0], 2)))

    # The segments: the first one, and the one with the most other names (it has lists to damage).
    ends = [get(seg_end + 4 * i) for i in range(units)]
    starts = [0] + ends[:-1]
    segments = [(h.end + a, h.end + b) for a, b in zip(starts, ends)]

    def foreign_of(span):
        g = Columns(data, span[0], graph_sections, span[0], span[1], "a segment")
        return struct.unpack_from("<10I", data, g.spans[0][0])[1]

    chosen = []
    if segments:
        chosen.append(0)
        most = max(range(units), key=lambda i: foreign_of(segments[i]))
        if most != 0:
            chosen.append(most)
    for k in chosen:
        at, end = segments[k]
        g = Columns(data, at, graph_sections, at, end, "a segment")
        r = Columns(data, g.end, row_sections, g.end, end, "a segment")
        tag = f"segment {k}"
        for i, name in enumerate(GRAPH_NAMES):
            found.append((f"{tag}, graph directory, the end of {name} + 1", words([(at + 4 * i, get(at + 4 * i) + 1)])))
        found.append((f"{tag}, graph directory, every end as 2^32 - 1", words([(at + 4 * i, 0xFFFFFFFF) for i in range(graph_sections)])))
        for i, name in enumerate(ROW_NAMES):
            found.append((f"{tag}, rows directory, the end of {name} + 1", words([(g.end + 4 * i, get(g.end + 4 * i) + 1)])))
        found.append((f"{tag}, rows directory, every end as 2^32 - 1", words([(g.end + 4 * i, 0xFFFFFFFF) for i in range(row_sections)])))
        c = g.spans[0][0]
        own, foreign, reads, texts, decided, made, made_strings, made_rows, lost, fits = struct.unpack_from("<10I", data, c)
        for i, name in enumerate(GRAPH_COUNTS):
            if name != "lost":
                found.append((f"{tag}, the count of {name} + 1", words([(c + 4 * i, get(c + 4 * i) + 1)])))
                found.append((f"{tag}, the count of {name} as 2^32 - 1", words([(c + 4 * i, 0xFFFFFFFF)])))
        for ends_at, items_at, name in ((16, 17, "refs"), (18, 19, "needs"), (20, 21, "edges"), (24, 25, "calls"), (26, 27, "chainNames")):
            e, items = g.spans[ends_at][0], g.spans[items_at]
            count = (items[1] - items[0]) // 4
            if own:
                found.append((f"{tag}, {name}: the last end + 1", words([(e + 4 * (own - 1), get(e + 4 * (own - 1)) + 1)])))
                found.append((f"{tag}, {name}: every end as 2^32 - 1", words([(e + 4 * i, 0xFFFFFFFF) for i in range(own)])))
            if count:
                found.append((f"{tag}, {name}: the first number as own + foreign", words([(items[0], own + foreign)])))
                found.append((f"{tag}, {name}: every number as 2^32 - 1", words([(items[0] + 4 * i, 0xFFFFFFFF) for i in range(count)])))
        if own:
            for i, name in ((12, "home"), (13, "name")):
                found.append((f"{tag}, {name}: the first text number as the count of texts", words([(g.spans[i][0], texts)])))
            # 255 is in no text of UTF-8. The homes and names of globals are read one at a time, and one that cannot be read must not become an empty one.
            for at_, name in ((g.spans[15][0], "first"), (g.spans[15][1] - 1, "last")):
                if g.spans[15][1] > g.spans[15][0]:
                    found.append((f"{tag}, texts: the {name} byte as 255", byte(at_, 255)))
            found.append((f"{tag}, sortedAt: the first as own", words([(g.spans[7][0], own)])))
            found.append((f"{tag}, holds: the last end + 1", words([(g.spans[22][0] + 4 * (own - 1), get(g.spans[22][0] + 4 * (own - 1)) + 1)])))
            flags_at = g.spans[9][0]
            first = struct.unpack_from("<H", data, flags_at)[0]
            for bit, name in ((32, "decided"), (64, "an adds row"), (128, "a graph row"), (256, "a chain row"), (512, "a madeAs row"), (1024, "a flag that there is not")):
                changed = bytearray(data)
                changed[flags_at:flags_at + 2] = struct.pack("<H", first ^ bit)
                found.append((f"{tag}, flags: the first function with and without {name}", bytes(changed)))
            for ends_at, name in ((38, "madeEnd"), (40, "madeStringEnd"), (42, "madeRowEnd"), (14, "textEnd")):
                span = g.spans[ends_at]
                if span[1] > span[0]:
                    found.append((f"{tag}, {name}: the last + 1", words([(span[1] - 4, get(span[1] - 4) + 1)])))
            for i, name in ((0, "stringEnd"), (2, "rowEnd"), (4, "addsEnd"), (6, "graphEnd"), (8, "chainEnd")):
                span = r.spans[i]
                if span[1] > span[0]:
                    found.append((f"{tag}, rows part, {name}: the last + 1", words([(span[1] - 4, get(span[1] - 4) + 1)])))
                    found.append((f"{tag}, rows part, {name}: every end as 2^32 - 1", words([(span[0] + 4 * j, 0xFFFFFFFF) for j in range((span[1] - span[0]) // 4)])))
        if own > 1:
            found.append((f"{tag}, names: the first two own names exchanged", swapped(g.spans[4][0], g.spans[4][0] + 8, 8)))
            found.append((f"{tag}, sortedAt: the first two exchanged", swapped(g.spans[7][0], g.spans[7][0] + 4, 4)))
        if foreign > 1:
            a = g.spans[4][0] + 8 * own
            found.append((f"{tag}, names: the first two other names exchanged, lane A", swapped(a, a + 8, 8)))
        if foreign:
            found.append((f"{tag}, foreignAsk: the first as 4", byte(g.spans[8][0], 4)))
    return [(what, changed) for what, changed in found if changed != data]


def kind_of(path):
    """What a file of the caches is: the kind of an entry of the store, or else the end of its name."""
    name = os.path.basename(path)
    if name.endswith(".ecuk"):
        header = read(path)[:12]
        if header[:4] == b"ECUK":
            return f"entry of kind {int.from_bytes(header[8:12], 'little')}"
    return os.path.splitext(name)[1] or name


HASHED = {}


def hashed(data):
    """The hash by which the index names a file with this content (facts_files.hash128, which is slow, so each content is hashed once)."""
    key = hashlib.md5(data).digest()
    if key not in HASHED:
        HASHED[key] = facts_files.hash128(data)
    return HASHED[key]


def solver_files(folder):
    """The contents of the state files and of the definitions files of the monomorphizer in the caches under `folder`."""
    found = {"state": [], "definitions": []}
    for path in files_of(folder, SOLVER_FILE):
        content = read(path)[facts_files.HEADER:]
        found["definitions" if b"definitions " in content[:16] else "state"].append(content)
    return found


class Check:
    def __init__(self, args):
        self.failures = self.checks = 0
        folder = os.path.join(SMALL, CASE)
        with open(os.path.join(SMALL, "cases.json"), encoding="utf-8") as f:
            case = json.load(f)[CASE]
        self.base = common.read_sources(folder)
        self.edited = common.apply_edit(self.base, case["edit"])
        with open(os.path.join(folder, "elm.json"), encoding="utf-8") as f:
            self.elm_json = f.read()
        self.args = args
        self.site = self.new_site("main")

    def state(self, i):
        """The program with another result and other text in every module for each `i`."""
        files = {name: text + f"\n\n-- state {i}\n" for name, text in self.edited.items()}
        files["A.elm"] = files["A.elm"].replace(", String.fromInt (", f", String.fromInt ({i} + ", 1)
        return files

    def new_site(self, name):
        site = common.Site(self.args.eco, os.path.join(self.args.out, name), self.elm_json)
        # Where the files are damaged and sealed again, a build may find the state file wrong and go on without it.
        site.may_fall_back = name.startswith("damage")
        return site

    def said(self, process):
        """The log of a build that `start` began, once it has ended."""
        log = process.communicate(timeout=600)[0].decode("utf-8", "replace")
        self.check("a build beside another uses the stored state file to the end", self.site.may_fall_back or not common.fell_back(log), common.fell_back(log) or "")
        return log

    def check(self, what, ok, detail=""):
        self.checks += 1
        if not ok:
            self.failures += 1
            print(f"FAIL {what} {detail}".rstrip(), flush=True)

    def named(self, what, folder):
        """The index names the two files of the monomorphizer that are beside it. Returns (state file, definitions file, index), or None when one of
        them is not there once."""
        files = solver_files(folder)
        indexes = list(facts_files.entries(os.path.join(folder, "eco-stuff"))[facts_files.INDEX].values())
        counts = len(files["state"]), len(files["definitions"]), len(indexes)
        self.check(f"{what}: one state file, one definitions file, one index", counts == (1, 1, 1), str(counts))
        if counts != (1, 1, 1):
            return None
        said, _, _ = facts_files.index_of(indexes[0], {})
        for kind in ("state", "definitions"):
            self.check(f"{what}: the index names the {kind} file that is there", said[kind] == hashed(files[kind][0]), f"{said[kind]} against {hashed(files[kind][0])}")
        return files["state"][0], files["definitions"][0], indexes[0]

    def names(self):
        with open(os.path.join(SMALL, "cases.json"), encoding="utf-8") as f:
            case = json.load(f)[OLDER_CASE]
        first = common.read_sources(os.path.join(SMALL, OLDER_CASE))
        edited = common.apply_edit(first, case["then"][0])
        unused = common.apply_edit(edited, case["edit"])
        head, rest = unused["Lo.elm"].split("\n", 1)
        moved = {**unused, "Lo.elm": head + "\n\n-- a comment that moves the code\n" + rest}
        again = {**moved, "Lo.elm": moved["Lo.elm"].replace("i > 100", "i > 101")}
        site = self.new_site("names")
        site.config = SKIP
        left = None
        for what, files, line, same in (
            ("names, the first build", first, r"^FACTS skipped=0 reason=no-index", None),
            ("names, an edit", edited, r"^FACTS skipped=1", None),
            ("names, an edit of what nothing uses", unused, r"endedAt=check2", False),
            ("names, an edit that only moves code", moved, r"endedAt=check1", True),
            ("names, an edit after that", again, r"^FACTS skipped=1", None),
            ("names, the edit taken back", moved, r"^FACTS skipped=1", None),
        ):
            site.write(site.warm_dir, files)
            build = site.run(site.warm_dir, "out", caches=True)
            self.check(f"{what}: output", build.data is not None and build.data == site.clean(files)[0].data)
            self.check(f"{what}: what it says", re.search(line, build.log, re.M) is not None, str(re.findall(r"^FACTS (?:skipped|last).*|endedAt=\S*", build.log, re.M)))
            now = self.named(what, site.warm_dir)
            if same is not None and now and left:
                self.check(f"{what}: {'the files and the index of the build before' if same else 'new files, and the rest of the index as before'}",
                           now == left if same else now[:2] != left[:2] and facts_files.index_of(now[2], {})[1] == facts_files.index_of(left[2], {})[1])
            left = now

    def build(self, what, files, last):
        """A build on the caches, which must find the facts before it as `last` says, and leave what a clean build leaves. With `last` None nothing
        has changed, so it ends before it comes to the facts, and leaves those that are there."""
        site = self.site
        site.write(site.warm_dir, files)
        build = site.run(site.warm_dir, "out", caches=True)
        clean, _, facts = site.clean(files)
        self.check(f"{what}: output", build.data is not None and build.data == clean.data, "" if build.data else build.log[-300:])
        said = re.search(r"^FACTS last=(\S+)", build.log, re.M)
        self.check(f"{what}: what it says of the last facts", re.fullmatch(last, said[1]) if said and last else said is None and last is None, said[0] if said else "no line")
        self.check(f"{what}: read back", (re.search(r"^FACTS verified=1", build.log, re.M) is not None) == (last is not None))
        problem = facts_files.difference(facts_files.load(site.warm_dir), facts)
        self.check(f"{what}: facts", not problem, str(problem))
        self.named(what, site.warm_dir)

    def damage(self):
        site = self.site
        self.build("damage: the first build", self.base, "no-index")
        before = self.parts_of_last(site)
        self.build("damage: the edit", self.edited, "ok")
        after = self.parts_of_last(site)
        self.build("damage: the edit taken back", self.base, "ok")
        # The last build is that of the base. The file of a part of the edited program is there from before, and no index names it.
        kinds = [
            ("part of the last build only", before - after, "(no|damaged)-part.*"),
            ("part of both", before & after, "(no|damaged)-part.*"),
            ("part of the next build only", after - before, "ok"),
            ("index", {os.path.basename(path) for path in files_of(site.warm_dir, facts_files.INDEX)}, "(no|damaged)-index"),
        ]
        for name, names, last in kinds:
            damages = {
                "removed": None,
                "emptied": lambda d: b"",
                "cut by one byte": lambda d: d[:-1],
                "cut in half": lambda d: d[:len(d) // 2],
                "cut in the header": lambda d: d[:50],
                "longer": lambda d: d + b"\0",
                "a bit of the kind": lambda d: flip(d, 8),
                "a bit of the header": lambda d: flip(d, 60),
                "a bit of the content": lambda d: flip(d, 112 + (len(d) - 112) // 2),
                "the last bit": lambda d: flip(d, len(d) - 1),
                "another good file": "other",
            }
            for how, change in damages.items():
                what = f"damage {name} {how}"
                paths = [p for kind in (facts_files.PART, facts_files.INDEX) for p in files_of(site.warm_dir, kind) if os.path.basename(p) in names]
                other = files_of(site.warm_dir, facts_files.PART)[-1]
                self.check(f"{what}: there is one", len(paths) > 0 and other != paths[0])
                if change is None:
                    os.remove(paths[0])
                else:
                    write(paths[0], read(other) if change == "other" else change(read(paths[0])))
                self.build(what, self.edited, last)
                self.build(f"{what}: the build after", self.base, "ok")

    def parts_of_last(self, site):
        """The names of the files that the index of the last build names: those of the parts."""
        index, = facts_files.entries(os.path.join(site.warm_dir, "eco-stuff"))[facts_files.INDEX].values()
        said, parts, _ = facts_files.index_of(index, {})
        return {f"{file}.ecuk" for _, file in parts}

    def failed(self):
        self.build("failed: before", self.base, None)
        before = facts_files.entries(self.site.warm_dir)
        broken = {**self.base, "M2.elm": self.base["M2.elm"] + "\n\nbroken : Int\nbroken =\n    \"text\"\n"}
        self.site.write(self.site.warm_dir, broken)
        build = self.site.run(self.site.warm_dir, "failed", caches=True)
        self.check("failed: it fails", build.data is None)
        self.check("failed: no file changed", facts_files.entries(self.site.warm_dir) == before)
        self.build("failed: the build after", self.edited, "ok")

    def off(self):
        site = self.new_site("off")
        site.config = OFF
        site.write(site.warm_dir, self.base)
        build = site.run(site.warm_dir, "out", caches=True)
        self.check("off: output", build.data == self.site.clean(self.base)[0].data)
        found = facts_files.entries(site.warm_dir)
        self.check("off: no files", not any(found.values()))
        self.check("off: no line", not re.search(r"^FACTS", build.log, re.M))
        site = self.new_site("skip")
        site.config = SKIP
        site.write(site.warm_dir, self.base)
        build = site.run(site.warm_dir, "out", caches=True)
        self.check("skip, the first build: output", build.data == self.site.clean(self.base)[0].data)
        self.check("skip, the first build: the facts of a clean build", not facts_files.difference(facts_files.load(site.warm_dir), self.site.clean(self.base)[2]))
        self.check("skip, the first build: what it says", re.search(r"^FACTS skipped=0 reason=no-index", build.log, re.M) and re.search(r"^FACTS written=1", build.log, re.M))

    def older(self):
        with open(os.path.join(SMALL, "cases.json"), encoding="utf-8") as f:
            case = json.load(f)[OLDER_CASE]
        folder = os.path.join(SMALL, OLDER_CASE)
        first = common.read_sources(folder)
        second = common.apply_edit(first, case["then"][0])
        unused = common.apply_edit(second, case["edit"])
        third = {**unused, "Lo.elm": unused["Lo.elm"].replace("i > 100", "i > 101")}
        before = self.site
        for how, last in (("off", "no-index"), ("not written", "no-index"), ("written", "ok")):
            what = f"older, facts {how}"
            site = self.site = self.new_site("older-" + how.replace(" ", "-"))
            self.build(f"{what}: the first program", first, "no-index")
            settings = site.config
            folders = {os.path.dirname(path) for path in files_of(site.warm_dir, facts_files.INDEX)}
            site.write(site.warm_dir, second)
            if how == "off":
                site.config = OFF
            if how == "not written":
                for path in folders:
                    os.chmod(path, 0o555)
                if os.geteuid() == 0:
                    site.under = kept_from_writing(folders)
            build = site.run(site.warm_dir, "out", caches=True)
            site.under = []
            for path in folders:
                os.chmod(path, 0o755)
            site.config = settings
            self.check(f"{what}: output of the second", build.data == site.clean(second)[0].data)
            self.check(f"{what}: what it says of the second", (re.search(r"^FACTS written=1", build.log, re.M) is not None) == (how == "written"))
            site.write(site.warm_dir, unused)
            build = site.run(site.warm_dir, "out", caches=True)
            self.check(f"{what}: the build with an unused change ends early", "endedAt=check2" in build.log)
            self.build(f"{what}: the build after", third, last)
            if how == "off":
                site.config = OFF
                site.write(site.warm_dir, first)
                site.run(site.warm_dir, "out", caches=True)
                site.config = settings
                self.build(f"{what}: the build after, with an edit that no build ended early for", second, "other-state-file")
        self.site = before

    def at_once(self):
        """The second build starts after `wait` seconds, with the source changed. A build that reads its sources in between may see either.

        The builds between are of states that come only once. What a build does with a module file that the other build has replaced is checked by
        check-module-files.py."""
        site = self.site
        cleans = {name: site.clean(files) for name, files in (("base", self.base), ("edited", self.edited))}
        outputs = [clean[0].data for clean in cleans.values()]
        # With --only at_once this is the first build of the folder.
        self.build("at once: before", self.state(0), "ok|no-index")
        for i, wait in enumerate((0, 0.02, 0.05, 0.1, 0.2, 0.3, 0.5, 0.8)):
            what = f"at once {wait}"
            if i % 2 == 0:
                store = os.path.join(site.warm_dir, "eco-stuff")
                shutil.move(store, os.path.join(self.args.out, f"moved-{i}"))
            site.write(site.warm_dir, self.base)
            running = [self.start("one")]
            time.sleep(wait)
            site.write(site.warm_dir, self.edited)
            running.append(self.start("two"))
            for name, process in zip(("one", "two"), running):
                log = self.said(process)
                out = os.path.join(site.warm_dir, f"{name}.mlir")
                self.check(f"{what}: {name} ends", process.returncode == 0, log.split("[gc-stats]")[0][-900:])
                if process.returncode == 0:
                    self.check(f"{what}: {name}: output", read(out) in outputs[1:] if name == "two" else read(out) in outputs, f"that of {[n for n, o in zip(cleans, outputs) if o == read(out)] or 'neither'}")
            facts = facts_files.load(site.warm_dir)
            self.check(f"{what}: whole facts", facts is None or any(not facts_files.difference(facts, clean[2]) for clean in cleans.values()))
            self.build(f"{what}: the build after", self.state(2 * i + 1), ".*")
            self.build(f"{what}: the build after that", self.state(2 * i + 2), "ok")

    def at_once_held(self):
        """A build is stopped as soon as the index in the store is another file than before, which is when it has put its own there. Then another
        build of another state runs from start to end, and the first goes on. What it reads back after that is the index of the other build.

        A stop can come too late, after the build has read the index back, and then the try shows nothing. So each mode is tried until two builds said
        that they found another index, 12 times at most."""
        if not hasattr(signal, "SIGSTOP"):
            return
        before = self.site
        for mode in ("verify", "partial"):
            site = self.site = self.new_site(f"at-once-held-{mode}")
            site.config = {"names": {"facts": mode, "factsMost": 0}}
            # The build that is stopped is of the program with the edit, and the other of the program without it, so the facts of the two differ in
            # more than a number: a build that took the other's for its own would find that out.
            unedited = {name: text + "\n\n-- state 51\n" for name, text in self.base.items()}
            unedited["A.elm"] = unedited["A.elm"].replace(", String.fromInt (", ", String.fromInt (51 + ", 1)
            states = [self.state(50), unedited, self.state(52)]
            wanted = [site.clean(files)[0].data for files in states]
            site.write(site.warm_dir, self.base)
            self.check(f"at once, held, {mode}: the first build", site.run(site.warm_dir, "out", caches=True).data is not None)
            site.keep()
            said = 0
            for attempt in range(12):
                what = f"at once, held, {mode}, try {attempt}"
                if attempt:
                    site.restore()
                index = files_of(site.warm_dir, facts_files.INDEX)
                if len(index) != 1:
                    self.check(f"{what}: one index", False, str(index))
                    break
                was = os.stat(index[0]).st_ino
                site.write(site.warm_dir, states[0])
                one = self.start("one")
                held = False
                try:
                    while one.poll() is None:
                        try:
                            if os.stat(index[0]).st_ino != was:
                                one.send_signal(signal.SIGSTOP)
                                os.waitpid(one.pid, os.WUNTRACED)
                                held = True
                                break
                        except FileNotFoundError:
                            pass
                    site.write(site.warm_dir, states[1])
                    two = site.run(site.warm_dir, "two", caches=True)
                finally:
                    if held:
                        one.send_signal(signal.SIGCONT)
                log = self.said(one)
                with open(os.path.join(site.warm_dir, f"one-{attempt}.log"), "w", encoding="utf-8") as f:
                    f.write(log)
                self.check(f"{what}: the build that was stopped ends", one.returncode == 0, log.split("[gc-stats]")[0][-600:])
                if one.returncode == 0:
                    self.check(f"{what}: the build that was stopped: output", read(os.path.join(site.warm_dir, "one.mlir")) == wanted[0])
                self.check(f"{what}: the other build: output", two.data is not None and two.data == wanted[1], "" if two.data else two.log.split("[gc-stats]")[0][-600:])
                lines = re.findall(r"^FACTS (?:predicted|verified|partial=1 compared)=0 reason=another-index", log, re.M)
                wrote = re.search(r"^FACTS written=1", log, re.M) is not None
                if held and wrote and one.returncode == 0:
                    # It wrote its index and was stopped before its end, so what it read back after the stop was the other's.
                    self.check(f"{what}: it read the index back before the stop, or says that it found another", lines or re.search(r"^FACTS verified=1|^FACTS partial=1 compared=1", log, re.M), "no line")
                said += bool(lines)
                site.write(site.warm_dir, states[2])
                after = site.run(site.warm_dir, "out", caches=True)
                self.check(f"{what}: the build after: output", after.data is not None and after.data == wanted[2], "" if after.data else after.log.split("[gc-stats]")[0][-600:])
                if said >= 2:
                    break
            self.check(f"at once, held, {mode}: a build found the index of another", said >= 1, f"none of {attempt + 1}")
        self.site = before

    def at_once_skip(self):
        """As `at_once`, with the value `skip` and no limit on how much of the program an edit may reach, so that the builds leave work out."""
        before = self.site
        site = self.site = self.new_site("at-once-skip")
        site.config = SKIP
        cleans = {name: site.clean(files)[0].data for name, files in (("base", self.base), ("edited", self.edited))}
        said = {}

        def after(what, files):
            site.write(site.warm_dir, files)
            build = site.run(site.warm_dir, "out", caches=True)
            self.check(f"{what}: output", build.data is not None and build.data == site.clean(files)[0].data, "" if build.data else build.log.split("[gc-stats]")[0][-900:])
            found = re.search(r"^FACTS skipped=([01])(?: reason=(\S+))?", build.log, re.M)
            word = "ended early" if found is None else "left work out" if found[1] == "1" else f"made everything: {found[2]}"
            said[word] = said.get(word, 0) + 1
            self.check(f"{what}: a reason of the list", not facts_reasons.unlisted(build.log), word)

        after("at once with skip: before", self.state(0))
        for i, wait in enumerate((0, 0.02, 0.05, 0.1, 0.2, 0.3, 0.5, 0.8, 1.2, 1.6)):
            what = f"at once with skip {wait}"
            site.write(site.warm_dir, self.base)
            running = [self.start("one")]
            time.sleep(wait)
            site.write(site.warm_dir, self.edited)
            running.append(self.start("two"))
            for name, process in zip(("one", "two"), running):
                log = self.said(process)
                out = os.path.join(site.warm_dir, f"{name}.mlir")
                self.check(f"{what}: {name} ends", process.returncode == 0, log.split("[gc-stats]")[0][-900:])
                if process.returncode == 0:
                    wanted = [cleans["edited"]] if name == "two" else list(cleans.values())
                    self.check(f"{what}: {name}: output", read(out) in wanted, f"that of {[n for n, o in cleans.items() if o == read(out)] or 'neither'}")
            after(f"{what}: then the first state", self.base)
            after(f"{what}: then the second state", self.edited)
            after(f"{what}: then a third state", self.state(i + 1))
        print("at once with skip, the builds after: " + ", ".join(f"{n} {word}" for word, n in sorted(said.items())), flush=True)
        self.site = before

    def damage_skip(self):
        """Every file of the caches, damaged before a build that would leave work out."""
        before = self.site
        site = self.site = self.new_site("damage-skip")
        site.config = SKIP
        third = self.state(1)
        site.write(site.warm_dir, self.base)
        first = site.run(site.warm_dir, "out", caches=True)
        self.check("damage with skip: the first build", first.data is not None, first.log[-300:])
        clean, _, facts = site.clean(self.edited)
        site.keep()
        store = os.path.join(site.warm_dir, "eco-stuff")
        kinds = {os.path.relpath(os.path.join(where, name), store): kind_of(os.path.join(where, name)) for where, _, names in os.walk(store) for name in names}
        chosen = []
        for kind in sorted(set(kinds.values())):
            files = sorted(f for f in kinds if kinds[f] == kind)
            most = 4 if kind == f"entry of kind {facts_files.PART}" else 2
            chosen += files if self.args.every_file or len(files) <= most else [files[i * (len(files) - 1) // (most - 1)] for i in range(most)]
        said = {}
        unread = 0

        def facts_problem(wanted):
            try:
                return facts_files.difference(facts_files.load(site.warm_dir), wanted)
            except (IndexError, AssertionError, ValueError, KeyError, UnicodeDecodeError) as e:
                return f"a file of the facts cannot be read ({type(e).__name__})"

        def note(kind, build):
            found = re.search(r"^FACTS skipped=([01])(?: reason=(\S+))?", build.log, re.M)
            word = "no line" if found is None else "left work out" if found[1] == "1" else found[2]
            said.setdefault(kind, {})
            said[kind][word] = said[kind].get(word, 0) + 1
            return word

        for file in chosen:
            path = os.path.join(store, file)
            others = [f for f in sorted(kinds) if f != file and kinds[f] == kinds[file] and read(os.path.join(site.kept, f)) != read(os.path.join(site.kept, file))]
            damages = {
                "removed": None,
                "emptied": lambda d: b"",
                "cut in half": lambda d: d[:len(d) // 2],
                "a bit of the content": lambda d: flip(d, len(d) - 1 - (len(d) - 1) // 3),
                "another file of its kind": "other",
            }
            for how, change in damages.items():
                if change == "other" and not others:
                    continue
                what = f"damage with skip: {kinds[file]}, {file}, {how}"
                site.restore()
                if change is None:
                    os.remove(path)
                else:
                    write(path, read(os.path.join(site.kept, others[0])) if change == "other" else change(read(path)))
                site.write(site.warm_dir, self.edited)
                build = site.run(site.warm_dir, "out", caches=True)
                self.check(f"{what}: output", build.data is not None and build.data == clean.data, "" if build.data else build.log.split("[gc-stats]")[0][-900:])
                word = note(kinds[file], build)
                self.check(f"{what}: what it says", word == "left work out" or word in FILE_REASONS, word)
                problem = facts_problem(facts)
                if problem and word == "left work out" and os.path.basename(file) in self.named_by_index(site):
                    # The build needed nothing of this part, and the index names its file as the last one did.
                    damaged = read(path) if os.path.exists(path) else None
                    write(path, read(os.path.join(site.kept, file)))
                    problem = facts_problem(facts)
                    if damaged is None:
                        os.remove(path)
                    else:
                        write(path, damaged)
                    unread += 1
                self.check(f"{what}: facts", not problem, str(problem))
                site.write(site.warm_dir, third)
                after = site.run(site.warm_dir, "out", caches=True)
                self.check(f"{what}: the build after", after.data is not None and after.data == site.clean(third)[0].data, "" if after.data else after.log.split("[gc-stats]")[0][-900:])
                note("the build after", after)
        for kind in sorted(said):
            print(f"damage with skip, {kind}: " + ", ".join(f"{n} {word}" for word, n in sorted(said[kind].items())), flush=True)
        print(f"damage with skip: {len(chosen)} of {len(kinds)} files; {unread} builds left work out and did not read the damaged file of a part", flush=True)
        self.site = before

    def damage_sealed(self):
        """The file of a part with a count or a position changed and its hash set right again, before a build that would leave work out."""
        before = self.site
        site = self.site = self.new_site("damage-sealed")
        site.config = SKIP
        site.write(site.warm_dir, self.base)
        first = site.run(site.warm_dir, "out", caches=True)
        self.check("damage, sealed: the first build", first.data is not None, first.log[-300:])
        clean, _, facts = site.clean(self.edited)
        site.keep()
        store = os.path.join(site.warm_dir, "eco-stuff")
        every = [os.path.join(where, name) for where, _, names in os.walk(store) for name in names if name.endswith(".ecuk")]
        self.check("damage, sealed: the hash of every entry is the one written here", all(read(path)[80:facts_files.HEADER].decode() == facts_files.hash128(read(path)[facts_files.HEADER:]) for path in every), f"{len(every)} entries")
        index_path, = files_of(site.warm_dir, facts_files.INDEX)
        index = read(index_path)
        self.check("damage, sealed: the index is sealed as the store seals it", facts_files.sealed(index[:facts_files.HEADER], index[48:80].decode(), index[facts_files.HEADER:]) == index)
        parts = facts_files.index_of(index[facts_files.HEADER:], {})[1]
        paths = {os.path.basename(path)[:-5]: os.path.relpath(path, store) for path in files_of(site.warm_dir, facts_files.PART)}
        said, worst, unseen, read_by_build = {}, 0, 0, []

        def facts_problem():
            try:
                return facts_files.difference(facts_files.load(site.warm_dir), facts)
            except (IndexError, AssertionError, ValueError, KeyError, UnicodeDecodeError) as e:
                return f"a file of the facts cannot be read ({type(e).__name__})"

        def one(label, file, how, changed):
            """Puts the changed bytes in the place of the file of a part, builds, and returns what the build says."""
            nonlocal worst, unseen
            what = f"damage, sealed: {label}, {how}"
            site.restore()
            old = os.path.join(store, paths[file])
            header = read(old)[:facts_files.HEADER]
            new = facts_files.hash128(changed)
            os.remove(old)
            os.makedirs(os.path.join(os.path.dirname(os.path.dirname(old)), new[:2]), exist_ok=True)
            write(os.path.join(os.path.dirname(os.path.dirname(old)), new[:2], new + ".ecuk"), facts_files.sealed(header, new, changed))
            body = index[facts_files.HEADER:]
            self.check(f"{what}: the index names the file once", body.count(bytes.fromhex(file)) == 1)
            write(index_path, facts_files.sealed(index[:facts_files.HEADER], index[48:80].decode(), body.replace(bytes.fromhex(file), bytes.fromhex(new))))
            site.write(site.warm_dir, self.edited)
            data, log, memory = self.watched("out")
            worst = max(worst, memory)
            self.check(f"{what}: output", data is not None and data == clean.data, "" if data else log.split("[gc-stats]")[0][-900:])
            found = re.search(r"^FACTS skipped=([01])(?: reason=(\S+))?", log, re.M)
            word = "no line" if found is None else "left work out" if found[1] == "1" else found[2]
            said.setdefault(how, {})
            said[how][word] = said[how].get(word, 0) + 1
            self.check(f"{what}: what it says", word == "left work out" or word in facts_reasons.listed(), word)
            if word == "left work out" and f"{new}.ecuk" in self.named_by_index(site):
                # The build did not come to what was changed, and the index names the file as the last one did.
                unseen += 1
            else:
                problem = facts_problem()
                self.check(f"{what}: facts", not problem, str(problem))
            return word

        # A part whose file the build opens says so when the file has another format.
        for label, file in parts:
            data = read(os.path.join(site.kept, paths[file]))[facts_files.HEADER:]
            self.check(f"damage, sealed: {label}: sealed as the store seals it", facts_files.sealed(read(os.path.join(site.kept, paths[file]))[:facts_files.HEADER], file, data) == read(os.path.join(site.kept, paths[file])))
            damages = sealed_damages(data)
            if one(label, file, *damages[0]) != "left work out":
                read_by_build.append((label, file, damages[1:]))
        chosen = read_by_build if self.args.every_file or len(read_by_build) <= 3 else [read_by_build[i * (len(read_by_build) - 1) // 2] for i in range(3)]
        for label, file, damages in chosen:
            for how, changed in damages:
                one(label, file, how, changed)
        for how in sorted(said):
            print(f"damage, sealed, {how}: " + ", ".join(f"{n} {word}" for word, n in sorted(said[how].items())), flush=True)
        print(f"damage, sealed: the build opens {len(read_by_build)} of {len(parts)} files of parts; every damage on {len(chosen)} of them; {unseen} builds left work out and did not come to the damage; at most {worst} MiB", flush=True)
        self.check("damage, sealed: the build opens the file of a part", len(read_by_build) > 0)
        self.site = before

    def damage_sealed_index(self):
        """The index with a count, a position or a number changed and its hash set right again, before a build that would leave work out."""
        before = self.site
        site = self.site = self.new_site("damage-sealed-index")
        site.config = SKIP
        site.write(site.warm_dir, self.base)
        first = site.run(site.warm_dir, "out", caches=True)
        self.check("damage, sealed index: the first build", first.data is not None, first.log[-300:])
        clean, _, facts = site.clean(self.edited)
        site.keep()
        index_path, = files_of(site.warm_dir, facts_files.INDEX)
        index = read(index_path)
        header, key, body = index[:facts_files.HEADER], index[48:80].decode(), index[facts_files.HEADER:]
        self.check("damage, sealed index: the index is sealed as the store seals it", facts_files.sealed(header, key, body) == index)
        # Without damage the build leaves work out: so a build below that made everything did so for the damage.
        site.write(site.warm_dir, self.edited)
        data, log, _ = self.watched("out")
        self.check("damage, sealed index: without damage the build leaves work out", data == clean.data and re.search(r"^FACTS skipped=1", log, re.M) is not None)
        damages = sealed_index_damages(body)
        said, worst = {}, 0
        for how, changed in damages:
            what = f"damage, sealed index: {how}"
            site.restore()
            write(index_path, facts_files.sealed(header, key, changed))
            site.write(site.warm_dir, self.edited)
            data, log, memory = self.watched("out")
            worst = max(worst, memory)
            self.check(f"{what}: output", data is not None and data == clean.data, "" if data else log.split("[gc-stats]")[0][-900:])
            found = re.search(r"^FACTS skipped=([01])(?: reason=(\S+))?", log, re.M)
            word = "no line" if found is None else "left work out" if found[1] == "1" else found[2]
            said[word] = said.get(word, 0) + 1
            self.check(f"{what}: what it says", word in FILE_REASONS and word in facts_reasons.listed(), word)
            try:
                problem = facts_files.difference(facts_files.load(site.warm_dir), facts)
            except (IndexError, AssertionError, ValueError, KeyError, UnicodeDecodeError, struct.error) as e:
                problem = f"a file of the facts cannot be read ({type(e).__name__})"
            self.check(f"{what}: facts", not problem, str(problem))
        print(f"damage, sealed index: {len(damages)} damages: " + ", ".join(f"{n} {word}" for word, n in sorted(said.items())) + f"; at most {worst} MiB", flush=True)
        self.check("damage, sealed index: there are damages", len(damages) > 100, str(len(damages)))
        self.site = before

    def watched(self, tag):
        """A build of the warm folder under the limit of `MOST_MEMORY`: its output or None, its log, and the most memory that it held at one
        time, in MiB. A build that asks for more than the limit fails there: a count that is read from a damaged file and believed must not
        take the memory of the machine. (The limit is on the data of the process, `ulimit -d`. One on its address space, `ulimit -v`, cannot be
        used: the runtime reserves more than 32 GiB of addresses when it starts.)"""
        out = os.path.join(self.site.warm_dir, f"{tag}.mlir")
        if os.path.exists(out):
            os.remove(out)
        process = self.start(tag, most_memory=MOST_MEMORY)
        timer = threading.Timer(600, process.kill)
        timer.start()
        log = process.stdout.read().decode("utf-8", "replace")
        _, status, usage = os.wait4(process.pid, 0)
        timer.cancel()
        code = os.waitstatus_to_exitcode(status)
        process.returncode = code
        if code != 0 or not os.path.exists(out):
            return None, f"exit code {code}\n{log}", usage.ru_maxrss // 1024
        return read(out), log, usage.ru_maxrss // 1024

    def named_by_index(self, site):
        """The names of the files that the one index in the caches names, or none when there is not one index that can be read."""
        found = facts_files.entries(os.path.join(site.warm_dir, "eco-stuff"))[facts_files.INDEX]
        if len(found) != 1:
            return set()
        try:
            said, parts, _ = facts_files.index_of(next(iter(found.values())), {})
        except (IndexError, AssertionError, ValueError, KeyError, UnicodeDecodeError):
            return set()
        return {f"{file}.ecuk" for _, file in parts}

    def start(self, tag, most_memory=None):
        """Starts a build of the warm folder. With `most_memory`, in MiB, the build cannot hold more data than that."""
        site = self.site
        cmd = [self.args.eco, "make", "src/A.elm", "--optimize", "--stats", f"--output={tag}.mlir", "--config", "settings.json"]
        for name, d in common.LOCAL_PACKAGES:
            cmd += ["--local-package", f"eco/{name}={common.ROOT}/{d}"]
        if most_memory is not None:
            cmd = ["bash", "-c", f'ulimit -d {most_memory * 1024} && exec "$@"', "bash", *cmd]
        return subprocess.Popen(cmd, cwd=site.warm_dir, env=dict(os.environ, ECO_INCREMENTAL="1"), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--eco", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--every-file", action="store_true", help="damage with skip: every file of the caches, not two of each kind and four of the parts; damage, sealed: every part that the build reads, not three")
    ap.add_argument("--only", choices=["names", "damage", "failed", "off", "older", "at_once", "at_once_held", "at_once_skip", "damage_skip", "damage_sealed", "damage_sealed_index"], help="only this check")
    args = ap.parse_args()
    args.eco = os.path.abspath(args.eco)
    args.out = common.prepare_out(args.out)
    common.FACTS = "verify"
    c = Check(args)
    c.check("the reasons about a file are in the list of all reasons", FILE_REASONS <= facts_reasons.listed(), str(sorted(FILE_REASONS - facts_reasons.listed())))
    for part in (c.names, c.damage, c.failed, c.off, c.older, c.at_once, c.at_once_held, c.at_once_skip, c.damage_skip, c.damage_sealed, c.damage_sealed_index):
        if args.only not in (None, part.__name__):
            continue
        before = c.failures
        part()
        print(f"{part.__name__}: {'OK' if c.failures == before else 'FAILED'}", flush=True)
    print(f"facts-files: {'PASS' if c.failures == 0 else 'FAIL'}, {c.checks} checks, {c.failures} failed")
    sys.exit(1 if c.failures else 0)


if __name__ == "__main__":
    main()
