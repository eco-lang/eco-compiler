#!/usr/bin/env python3
"""The facts that a build leaves for the next one (names.facts, Compiler/Facts), with their files damaged, gone, or written by two builds at once.

A small program (test/incremental/small/random-1000) is built with `names.facts` set to `verify`. Such a build first looks at the facts of the
build before it, and prints `FACTS last=ok` when a build could use them all, or else why not. At its end it reads what it wrote
and generates the program again from it.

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

usage: check-facts-files.py --eco ECO --out DIR [--only CHECK] [--every-file]     DIR is under a build tree or the temp dir; exit 0 iff all is as described
"""

import argparse
import json
import os
import re
import shutil
import signal
import subprocess
import sys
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


def flip(data, at):
    return data[:at] + bytes([data[at] ^ 4]) + data[at + 1:]


# The reasons for making everything that a file of the caches can be the cause of (stored-facts.md, "The build that leaves work out"; CGEN_133).
FILE_REASONS = {"no-index", "damaged-index", "no-part", "damaged-part", "wrong-part", "no-readers", "damaged-readers", "wrong-readers", "other-state-file",
                "other-definitions-file", "no-state-file", "damaged-state-file", "unit-gone", "no-unit-cache"}


def kind_of(path):
    """What a file of the caches is: the kind of an entry of the store, or else the end of its name."""
    name = os.path.basename(path)
    if name.endswith(".ecuk"):
        header = read(path)[:12]
        if header[:4] == b"ECUK":
            return f"entry of kind {int.from_bytes(header[8:12], 'little')}"
    return os.path.splitext(name)[1] or name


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
        return common.Site(self.args.eco, os.path.join(self.args.out, name), self.elm_json)

    def check(self, what, ok, detail=""):
        self.checks += 1
        if not ok:
            self.failures += 1
            print(f"FAIL {what} {detail}".rstrip(), flush=True)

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
        """The names of the files that the index of the last build names: those of the parts, and the one with the readers."""
        index, = facts_files.entries(os.path.join(site.warm_dir, "eco-stuff"))[facts_files.INDEX].values()
        said, parts, _ = facts_files.index_of(index, {})
        return {f"{file}.ecuk" for file in [said["readers"]] + [file for _, file in parts]}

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
            build = site.run(site.warm_dir, "out", caches=True)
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
                log = process.communicate(timeout=600)[0].decode("utf-8", "replace")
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
                log = one.communicate(timeout=600)[0].decode("utf-8", "replace")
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
                log = process.communicate(timeout=600)[0].decode("utf-8", "replace")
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

    def named_by_index(self, site):
        """The names of the files that the one index in the caches names, or none when there is not one index that can be read."""
        found = facts_files.entries(os.path.join(site.warm_dir, "eco-stuff"))[facts_files.INDEX]
        if len(found) != 1:
            return set()
        try:
            said, parts, _ = facts_files.index_of(next(iter(found.values())), {})
        except (IndexError, AssertionError, ValueError, KeyError, UnicodeDecodeError):
            return set()
        return {f"{file}.ecuk" for file in [said["readers"]] + [file for _, file in parts]}

    def start(self, tag):
        site = self.site
        cmd = [self.args.eco, "make", "src/A.elm", "--optimize", "--stats", f"--output={tag}.mlir", "--config", "settings.json"]
        for name, d in common.LOCAL_PACKAGES:
            cmd += ["--local-package", f"eco/{name}={common.ROOT}/{d}"]
        return subprocess.Popen(cmd, cwd=site.warm_dir, env=dict(os.environ, ECO_INCREMENTAL="1"), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--eco", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--every-file", action="store_true", help="damage with skip: every file of the caches, not two of each kind and four of the parts")
    ap.add_argument("--only", choices=["damage", "failed", "off", "older", "at_once", "at_once_held", "at_once_skip", "damage_skip"], help="only this check")
    args = ap.parse_args()
    args.eco = os.path.abspath(args.eco)
    args.out = common.prepare_out(args.out)
    common.FACTS = "verify"
    c = Check(args)
    c.check("the reasons about a file are in the list of all reasons", FILE_REASONS <= facts_reasons.listed(), str(sorted(FILE_REASONS - facts_reasons.listed())))
    for part in (c.damage, c.failed, c.off, c.older, c.at_once, c.at_once_held, c.at_once_skip, c.damage_skip):
        if args.only not in (None, part.__name__):
            continue
        before = c.failures
        part()
        print(f"{part.__name__}: {'OK' if c.failures == before else 'FAILED'}", flush=True)
    print(f"facts-files: {'PASS' if c.failures == 0 else 'FAIL'}, {c.checks} checks, {c.failures} failed")
    sys.exit(1 if c.failures else 0)


if __name__ == "__main__":
    main()
