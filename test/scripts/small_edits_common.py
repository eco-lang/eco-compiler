"""What check-small-edits.py and fuzz-small-edits.py share: a small program that is built on the caches of the build before,
built clean, and compared.

A program is a dict from the path of a file under src/ to its text. `Site` is the work dir of one program: the folder `warm`,
whose caches (eco-stuff) live from build to build, and a folder of its own for each clean build.
"""

import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import tempfile
import threading

import facts_files
import facts_reasons

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
MARK = ".small-edits"
LOCAL_PACKAGES = (("kernel", "eco-kernel"), ("system", "system-kernel"), ("experimental", "experimental-kernel"))
# What a case may say under `expect`: the warm build after the edit skips work, ends at check 1 or check 2, or builds everything.
LEVELS = ("skip", "check1", "check2", "full")

# With "on", "predict" or "verify", every build is made with that value of `names.facts`, and the facts that a warm build leaves are compared
# with those of a clean one. With the last two, a warm build also says which parts an edit changes, and fails when it is wrong. The scripts set it from --facts before they start a build.
FACTS = None
# With "partial", a warm build first makes the parts that the edit concerns from their own nodes and the facts of the build before, then builds everything,
# and fails when the two are not the same (Compiler/Facts/PartialRun.elm).
# The value of `names.factsMost`, if it is not the default: 0 takes away the limit on how much of the program a prediction or a partial run may look at.
FACTS_MOST = None
# The builds of which neither the warm nor the clean one left facts, each with a reason.
WITHOUT_FACTS = []

# What each warm build predicted: (the case and its step, the fields of its line).
PREDICTIONS = []

# What the partial run of each warm build did: (the case and its step, the fields of its line, whether it was compared with the build and was the same).
PARTIALS = []
# With "skip", a warm build makes only those parts and takes the rest from the caches. What each such build said: (the case and its step, "skipped" or
# the reason for which it made everything).
SKIPS = []
# Over all warm builds that wrote facts: the asks that the lists of the readers cannot name (such a part joins in every build), and the asked types
# and layouts that no table of the build has.
PLACELESS = [0, 0]

# The build mode of every build: "optimized" (--optimize, and --debug where a case uses Debug) or "dev" (neither flag).
# The scripts set it from --build before they start a build.
BUILD_MODE = "optimized"

# Stored references (--references and --write-references of check-small-edits.py). A reference says what the clean build of one state of a case
# left, in hashes: `reference_of`. With REFERENCES set, a warm build is compared with the reference of its state when there is one, and the clean
# build of that state is not made. When the two differ, the clean build is made after all and the build is compared with it as without references,
# which says what differs; a build that then agrees with the clean build fails all the same, since the reference is of a compiler that makes other
# output and must be made again. A state without a reference is built clean. With REFERENCES_MADE set, the reference of every clean build that
# is made is put there.
#
# A reference is made by one compiler and read by others, so it has only what does not hang on the compiler's executable: not the keys of the
# units and the slices in the facts, nor the entries of the caches that are found by them (`facts_files.canonical`). Those are compared among the
# builds of one state in the run itself, of which the first build of a folder is a clean one (`Site.unlike_same_state`).
REFERENCES = None
REFERENCES_MADE = None
# The form of a file of references; a file of another form is not read.
REFERENCE_FORM = 2
# How many warm builds were compared with a reference alone, how many with a clean build for want of one, and how many differed from theirs; and
# how many builds were compared with another build of their state in the run, and how many of those with a first build of a folder.
REFERENCE_USE = {"taken": 0, "missing": 0, "differed": 0, "paired": 0, "with a first build": 0}
REFERENCE_LOCK = threading.Lock()


def default_jobs():
    return max(1, (os.cpu_count() or 2) // 2)


# --- the work dir -----------------------------------------------------------


def inside(path, folder):
    return path != folder and os.path.commonpath([path, folder]) == folder


def is_scratch(path):
    """Whether `path` lies in a build tree (a folder of the repository with a CMakeCache.txt) or in the temp dir."""
    if any(inside(path, os.path.realpath(d)) for d in (tempfile.gettempdir(), "/tmp")):
        return True
    folder = os.path.dirname(path)
    while inside(folder, os.path.realpath(ROOT)):
        if os.path.exists(os.path.join(folder, "CMakeCache.txt")):
            return True
        folder = os.path.dirname(folder)
    return False


def prepare_out(out):
    """Makes `out` an empty folder of ours and returns its real path. Exits if it is no place for one, or holds something else."""
    out = os.path.realpath(out)
    if not is_scratch(out):
        raise SystemExit(f"small-edits: --out must be under a build tree or the temp dir, not {out}")
    if os.path.exists(out):
        if not os.path.isdir(out) or (os.listdir(out) and not os.path.exists(os.path.join(out, MARK))):
            raise SystemExit(f"small-edits: {out} exists and is not ours")
        shutil.rmtree(out)
    os.makedirs(out)
    with open(os.path.join(out, MARK), "w", encoding="utf-8"):
        pass
    return out


# --- sources ----------------------------------------------------------------


def read_sources(folder):
    """The .elm files under `folder`/src."""
    src, files = os.path.join(folder, "src"), {}
    for where, _, names in os.walk(src):
        for name in names:
            if name.endswith(".elm"):
                path = os.path.join(where, name)
                with open(path, encoding="utf-8") as f:
                    files[os.path.relpath(path, src)] = f.read()
    return files


def apply_edit(files, edit):
    """The program after `edit`, a list of (file, old text, new text). Raises ValueError unless each old text is there once."""
    files = dict(files)
    for name, old, new in edit:
        count = files.get(name, "").count(old)
        if count != 1:
            raise ValueError(f"the text to change is {count} times in {name}")
        files[name] = files[name].replace(old, new)
    return files


def with_comments(files, lines):
    """The program with a comment of `lines` lines and blank lines before each top-level declaration that two blank lines
    precede, and blank lines at the end. Only positions change."""
    if lines == 0:
        return dict(files)
    comment = "\n\n\n" + "-- a comment\n" * lines + "\n\n"
    return {name: re.sub(r"\n\n\n(?=[a-z])", comment, text) + "\n" * lines for name, text in files.items()}


# --- builds -----------------------------------------------------------------


def md5(data):
    return hashlib.md5(data).hexdigest()


def facts_digest(facts):
    """One hash for a result of `facts_files.load`, or None for None."""
    if facts is None:
        return None
    return md5("".join(f"{label}={md5(data)};" for label, data in sorted(facts.items())).encode())


def fragments(store):
    """Of a result of `store_entries`, the fragments: name -> hash. A fragment is found by the hash of its bytes, so its name is the same with every
    compiler that makes the same code; the other entries are found by keys that have the stamp of the store in them."""
    return {name: md5(data) for name, data in store.items() if name.startswith("frag/")}


def reference_of(build, state, facts, folder):
    """What a clean build left that a clean build of another compiler with the same output leaves too, in hashes: of its output, or the message that
    it failed with; of its state file, if `state` has it; of its facts without what hangs on the executable (`facts_files.canonical`), if it wrote
    some, and whether it said that it wrote none; and of each fragment in its caches."""
    store = store_entries(folder)
    return {
        "output": None if build.data is None else md5(build.data),
        "error": error_text(build.log) if build.data is None else None,
        "state": None if not state else md5(state),
        "facts": facts_digest(facts_files.canonical(facts or None)),
        "written0": re.search(r"^FACTS written=0", build.log, re.M) is not None,
        "fragments": fragments(store) if store else None,
    }


class Build:
    """One run of the compiler: its output (None if it failed), its log, and what the log says about the caches."""

    def __init__(self, data, log):
        self.data = data
        self.log = log
        self.counters = parse_counters(log)
        # The lines STATE and CACHE of --stats: specs taken from the state file, and units taken from the fragment cache.
        self.taken = stat(log, "STATE", "taken") + stat(log, "CACHE", "hits")

    def used_caches(self):
        return self.taken > 0 or (self.counters or {}).get("endedAt") in ("check1", "check2")


def stat(log, line, key):
    found = re.search(rf"^{line} (?:.* )?{key}=(\d+)", log, re.M)
    return int(found.group(1)) if found else 0


def parse_counters(log):
    """The line `INCREMENTAL-STATS key=value ...` of the log as a dict, numbers as int, or None if there is none.

    Keys: endedAt (check1, check2, none), modulesDecoded, nodesDecoded, specsRedone, specsLookedAt, unitsReplayed, unitsBuilt,
    descriptorPool (all type descriptors under one key: hit, miss, or none when that was not asked for),
    rounds, fallback (the reason for a full build, or none)."""
    found = re.findall(r"^INCREMENTAL-STATS (.*)$", log, re.M)
    if not found:
        return None
    pairs = (word.split("=", 1) for word in found[-1].split() if "=" in word)
    return {key: int(value) if value.isdigit() else value for key, value in pairs}


def expectation_problem(level, counters):
    """What the counters of a warm build show against the level its case expects, or None."""
    if counters is None:
        return f"expected {level}, but the build printed no INCREMENTAL-STATS line"
    ended, fallback = counters.get("endedAt"), counters.get("fallback")
    if level in ("check1", "check2"):
        met = ended == level
    elif level == "skip":
        # A program whose one unit is the unit that changed has nothing to replay.
        replayed = counters.get("unitsReplayed", 0)
        one_unit = replayed + counters.get("unitsBuilt", 0) <= 1
        met = ended == "none" and fallback == "none" and (replayed > 0 or one_unit)
    else:
        met = ended == "none" and fallback not in (None, "none")
    return None if met else f"expected {level}, got " + " ".join(f"{k}={v}" for k, v in counters.items())


def first_difference(warm, clean):
    """Where two outputs first differ, in words."""
    at = next((i for i, (a, b) in enumerate(zip(warm, clean)) if a != b), min(len(warm), len(clean)))

    def around(data):
        return "".join(chr(b) if 32 <= b < 127 else "." for b in data[max(0, at - 24):at + 24])

    return f"first difference at byte {at} (warm {len(warm)} bytes, clean {len(clean)}): warm \"{around(warm)}\", clean \"{around(clean)}\""


def load_state_payload():
    """`state_payload` of check-incremental-build.py, which reads the solver's state file out of a project's caches."""
    path = os.path.join(ROOT, "test", "scripts", "check-incremental-build.py")
    spec = importlib.util.spec_from_file_location("check_incremental_build", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.state_payload


class Site:
    """The work dir of one program.

    `require` is the level of --require. With `state_file`, the solver's state file is compared too, so a clean build writes
    its caches as well; otherwise it keeps none. `counters` has the counters of every warm build that was compared."""

    def __init__(self, eco, folder, elm_json, config=None, debug=False, state_payload=None, require="none", main="A.elm"):
        self.eco, self.folder, self.elm_json, self.main = eco, folder, elm_json, main
        self.config, self.debug = config, debug
        self.case_config = config
        if FACTS:
            self.config = {**(config or {}), "names": {**(config or {}).get("names", {}), "facts": FACTS}}
            if FACTS_MOST is not None:
                self.config["names"]["factsMost"] = FACTS_MOST
        self.state_payload, self.require = state_payload, require
        self.warm_dir = os.path.join(folder, "warm")
        self.kept = os.path.join(folder, "kept")
        self.cleans = {}
        # What each build left for which a stored reference stood in for the clean build, by the state of the sources (`unlike_same_state`).
        self.left = {}
        self.counters = []
        os.makedirs(self.warm_dir)

    def write(self, where, files):
        """Makes the sources in `where` those of `files`. A file that is right already is not touched."""
        src = os.path.join(where, "src")
        there = read_sources(where)
        for name in there.keys() - files.keys():
            os.remove(os.path.join(src, name))
        for name, text in files.items():
            if there.get(name) != text:
                path = os.path.join(src, name)
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, "w", encoding="utf-8") as f:
                    f.write(text)
        with open(os.path.join(where, "elm.json"), "a+", encoding="utf-8") as f:
            f.seek(0)
            if not f.read():
                f.write(self.elm_json)

    def run(self, where, tag, caches):
        """Compiles the main module of `where`, which is src/A.elm unless the case names another."""
        mode = ["--optimize", *(["--debug"] if self.debug else [])] if BUILD_MODE == "optimized" else []
        cmd = [self.eco, "make", f"src/{self.main}", *mode, "--stats", f"--output={tag}.mlir"]
        if self.config:
            with open(os.path.join(where, "settings.json"), "w", encoding="utf-8") as f:
                json.dump(self.config, f)
            cmd += ["--config", "settings.json"]
        for name, d in LOCAL_PACKAGES:
            cmd += ["--local-package", f"eco/{name}={ROOT}/{d}"]
        env = dict(os.environ, ECO_INCREMENTAL="1" if caches else "0")
        try:
            r = subprocess.run(cmd, cwd=where, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
            code, log = r.returncode, r.stdout.decode("utf-8", "replace")
        except subprocess.TimeoutExpired as e:
            code, log = None, (e.stdout or b"").decode("utf-8", "replace") + "\nstopped after 600 s"
        with open(os.path.join(where, f"{tag}.log"), "w", encoding="utf-8") as f:
            f.write(log)
        out = os.path.join(where, f"{tag}.mlir")
        if code != 0 or not os.path.exists(out):
            return Build(None, f"exit code {code}\n{log}")
        with open(out, "rb") as f:
            return Build(f.read(), log)

    def clean(self, files):
        """The build of `files` from nothing, and its state file. Made once for each state of the sources."""
        key = json.dumps(files, sort_keys=True)
        if key not in self.cleans:
            where = os.path.join(self.folder, f"clean{len(self.cleans)}")
            os.makedirs(where)
            self.write(where, files)
            build = self.run(where, "out", caches=self.state_payload is not None or FACTS not in (None, "off"))
            self.cleans[key] = build, self.state_payload and self.state_payload(where), FACTS not in (None, "off") and facts_files.load(where)
            if REFERENCES_MADE is not None:
                made = reference_of(*self.cleans[key], where)
                with REFERENCE_LOCK:
                    REFERENCES_MADE[self.reference_key(files)] = made
        return self.cleans[key]

    def reference_key(self, files):
        """The name of a state of the sources in a file of references: a hash of the sources and of every setting that a clean build of them depends
        on. Of `names.facts` only whether facts are kept counts, since the first build of a program makes everything and leaves the same facts with
        every value that keeps them."""
        kept = "kept" if FACTS not in (None, "off") else str(FACTS)
        return md5(json.dumps([files, self.elm_json, self.case_config, self.debug, self.main, BUILD_MODE, kept], sort_keys=True).encode())

    def reference(self, files):
        """The stored reference of this state, or None."""
        return None if REFERENCES is None else REFERENCES.get(self.reference_key(files))

    def output_hash(self, files):
        """The hash of the output of a clean build of `files`, or None if it fails: from the reference of the state, or else from the build."""
        ref = self.reference(files)
        if ref is not None:
            return ref["output"]
        data = self.clean(files)[0].data
        return None if data is None else md5(data)

    def like_reference(self, ref, tag, warm, cold, fails, left):
        """Whether a warm build left what the reference of its state says, in all that `step` compares with a clean build and that does not hang on
        the compiler's executable. `left` is what the build left in the folder (`left_in`)."""
        if fails:
            return warm.data is None and ref["output"] is None and error_text(warm.log) == ref["error"]
        if warm.data is None or ref["output"] != md5(warm.data):
            return False
        if self.state_payload:
            state = self.state_payload(self.warm_dir)
            if state is None or ref["state"] != md5(state):
                return False
        if FACTS == "skip" and not cold:
            if ref["fragments"] is None:
                return False
            if any(left["store"].get(name) != hashed for name, hashed in ref["fragments"].items()):
                return False
        if FACTS not in (None, "off"):
            if left["facts"] is None:
                # Neither build left facts: right only when the clean build said that it writes none, and the warm build wrote none.
                if not (ref["facts"] is None and ref["written0"] and not re.search(r"^FACTS written=1", warm.log, re.M)):
                    return False
                WITHOUT_FACTS.append(tag)
            elif ref["facts"] != facts_digest(facts_files.canonical(left["facts"])):
                return False
        return True

    def left_in(self):
        """What the last build left in the warm folder, as far as it is compared: its facts (`facts_files.load`) and the hashes of the entries of its
        caches that are found by a key or a hash, each only if the value of names.facts has it compared."""
        return {
            "facts": facts_files.load(self.warm_dir) if FACTS not in (None, "off") else None,
            "store": {name: md5(data) for name, data in store_entries(self.warm_dir).items()} if FACTS == "skip" else None,
        }

    def unlike_same_state(self, tag, files, cold, left):
        """What a build left otherwise than the other builds of the same state of the sources in this run of the case.

        A stored reference stands in for the clean build, and it cannot say what hangs on the compiler's executable: the keys of the units and the
        slices in the facts, and the entries of the caches that are found by such keys. A clean build of the compiler under test says it, and the
        first build of a folder is one: it has no caches to take from. So what each build leaves is kept by its state, and compared with what the
        builds of that state before it left: the facts byte for byte, and every entry in the caches of a first build must be in the caches of a build
        on caches, with the same bytes. The mode edit reaches the edited program on caches and the mode reverse starts from it, so both states of a
        case are compared with a first build when both modes run. A state that only builds on caches reach (the later edits of a chain, the comments)
        has the comparison among those builds alone, and for it the reference is all there is."""
        if FACTS in (None, "off"):
            return []
        mine = {"tag": tag, "cold": cold, "facts": left["facts"] and facts_digest(left["facts"]), "store": left["store"]}
        others = self.left.setdefault(json.dumps(files, sort_keys=True), [])
        wrong = []
        for other in others:
            if other["facts"] != mine["facts"]:
                wrong.append(f"the facts are not those that the build {other['tag']} left for the same sources, {'a first build' if other['cold'] else 'a build on caches'}")
            for first, later in ((other, mine), (mine, other)):
                if first["cold"] and not later["cold"] and first["store"] is not None and later["store"] is not None:
                    lacking = sorted(name for name, hashed in first["store"].items() if later["store"].get(name) != hashed)
                    if lacking:
                        wrong.append(f"the caches after {later['tag']} lack {len(lacking)} of the {len(first['store'])} entries of the first build {first['tag']} "
                                     f"of the same sources, or have them otherwise: {', '.join(lacking[:4])}")
        with REFERENCE_LOCK:
            REFERENCE_USE["paired"] += bool(others)
            REFERENCE_USE["with a first build"] += any(other["cold"] != cold for other in others)
        others.append(mine)
        return wrong

    def clean_dir(self, files):
        """The folder of the clean build of `files`, which `clean` has made."""
        key = json.dumps(files, sort_keys=True)
        return os.path.join(self.folder, f"clean{list(self.cleans).index(key)}")

    def start(self, tag, files, fails=False):
        """Forgets the caches and builds `files` with empty ones. Returns what is wrong."""
        store = os.path.join(self.warm_dir, "eco-stuff")
        if os.path.exists(store):
            shutil.rmtree(store)
        return self.step(tag, files, cold=True, fails=fails)

    def step(self, tag, files, expect=None, cold=False, fails=False, parts=None, gives_up=()):
        """Builds `files` on the caches that are there and compares with the clean build. Returns what is wrong.

        With `fails` both builds must fail with one message. `parts` is the largest number of parts that may be predicted to change.
        `gives_up` are the reasons for which the partial run of this case may give up, beside `too-many`."""
        self.write(self.warm_dir, files)
        warm = self.run(self.warm_dir, tag, caches=True)
        ref = self.reference(files)
        left = self.left_in() if ref is not None and not fails and warm.data is not None else None
        if ref is not None and self.like_reference(ref, tag, warm, cold, fails, left):
            with REFERENCE_LOCK:
                REFERENCE_USE["taken"] += 1
            wrong = [] if fails else self.unlike_same_state(tag, files, cold, left)
        else:
            if REFERENCES is not None:
                with REFERENCE_LOCK:
                    REFERENCE_USE["missing" if ref is None else "differed"] += 1
            wrong = self.unlike_clean(tag, warm, files, cold, fails)
            if ref is not None and not wrong:
                wrong = ["the build left what a clean build of this compiler leaves, and not what the stored reference of this state says: the references "
                         "are of a compiler that leaves something else, and must be made again if the difference is meant (--write-references)"]
            if wrong or fails or warm.data is None:
                return wrong
        if fails:
            return wrong
        if FACTS in ("predict", "verify", "partial") and not cold:
            wrong += self.prediction_problem(tag, warm.log, parts)
        if FACTS == "partial" and not cold:
            wrong += self.partial_problem(tag, warm.log, gives_up)
        if FACTS == "skip" and not cold:
            wrong += self.skip_problem(tag, warm.log, gives_up)
        if FACTS is None and not cold:
            # With the settings as they are without a word of ours, a build may leave work out or not. What it did is counted.
            self.skip_problem(tag, warm.log, gives_up)
        if FACTS == "off" and re.search(r"^FACTS ", warm.log, re.M):
            wrong.append("a build with names.facts off has a line FACTS")
        if FACTS not in (None, "off"):
            placeless = re.search(r"^FACTS written=1 .*asksWithoutPlace=(\d+) asksOfNoTable=(\d+)", warm.log, re.M)
            if placeless:
                PLACELESS[0] += int(placeless[1])
                PLACELESS[1] += int(placeless[2])
            last = re.search(r"^FACTS last=(\S+)", warm.log, re.M)
            if last and last[1] != ("no-index" if cold else "ok"):
                wrong.append(f"the facts of the build before cannot be used: {last[1]}")
        if not cold:
            self.counters.append(warm.counters)
            if not warm.used_caches():
                wrong.append("the build took nothing from the caches, so it shows nothing")
            if self.require == "expect" and expect:
                problem = expectation_problem(expect, warm.counters)
                wrong += [problem] if problem else []
        return wrong

    def unlike_clean(self, tag, warm, files, cold, fails):
        """What a warm build left otherwise than the clean build of its state, which is made here if it was not yet."""
        clean, clean_state, clean_facts = self.clean(files)
        if fails:
            return failure_problem(warm, clean)
        for what, build in (("clean", clean), ("warm", warm)):
            if build.data is None:
                return [f"the {what} build failed: {failure(build.log)}"]
        wrong = []
        if warm.data != clean.data:
            wrong.append(f"the output is not that of a clean build; {first_difference(warm.data, clean.data)}")
        if self.state_payload:
            state = self.state_payload(self.warm_dir)
            if state is None or clean_state is None:
                wrong.append("a build did not leave exactly one state file")
            elif state != clean_state:
                wrong.append(f"the state file is not that of a clean build; {first_difference(state, clean_state)}")
        if FACTS == "skip" and not cold:
            wrong += store_problem(self.warm_dir, self.clean_dir(files))
        if FACTS not in (None, "off"):
            facts = facts_files.load(self.warm_dir)
            if facts is None and clean_facts is None and re.search(r"^FACTS written=0", clean.log, re.M) and not re.search(r"^FACTS written=1", warm.log, re.M):
                WITHOUT_FACTS.append(tag)
            else:
                problem = facts_files.difference(facts, clean_facts)
                wrong += [f"the facts are not those of a clean build; {problem}"] if problem else []
        return wrong

    def prediction_problem(self, tag, log, most):
        """What is wrong with what a warm build predicted. The build itself has compared it with what changed."""
        if re.search(r"^FACTS written=0", log, re.M) or not re.search(r"^FACTS written=1", log, re.M):
            return []
        found = re.search(r"^FACTS (predicted=.*)", log, re.M)
        if not found:
            return ["the build did not predict what the edit changes"]
        said = dict(field.split("=", 1) for field in found[1].split())
        PREDICTIONS.append((f"{os.path.basename(self.folder)} {tag}", said))
        if said["predicted"] != "1":
            return [f"no prediction was made: {said.get('reason')}"]
        if said["gaveUp"] not in ("no", "too-many", "fifth-round"):
            return [f"the prediction gave up: {said['gaveUp']}"]
        if most is not None and int(said["parts"]) > most:
            return [f"{said['parts']} parts were predicted to change ({said['why']}), {said['changed']} did, and the case allows {most}"]
        return []

    def partial_problem(self, tag, log, gives_up=()):
        """What is wrong with the partial run of a warm build. The build itself has compared what the run made with what it made.

        A run that gives up shows nothing, and a build that skips work would make everything then. So it is a fault of the case, unless the
        reason is that the edit reaches more than half of the program (`too-many`) or the case names it."""
        if re.search(r"^FACTS written=0", log, re.M) or not re.search(r"^FACTS written=1", log, re.M):
            return []
        refused = re.search(r"^FACTS partial=0 reason=(\S+)", log, re.M)
        if refused:
            PARTIALS.append((f"{os.path.basename(self.folder)} {tag}", {"partial": "0", "gaveUp": refused[1]}, False))
            return [f"no partial run was made: {refused[1]}"]
        found = re.search(r"^FACTS (partial=1 gaveUp=.*)", log, re.M)
        if not found:
            return ["the build made no partial run"]
        said = dict(field.split("=", 1) for field in found[1].split())
        same = bool(re.search(r"^FACTS partial=1 compared=1 same=1", log, re.M))
        joined = re.search(r"^FACTS (partialJoined=.*)", log, re.M)
        if joined:
            said.update(field.split("=", 1) for field in joined[1].split())
        PARTIALS.append((f"{os.path.basename(self.folder)} {tag}", said, same))
        # A run that says that nothing changed says so of every part, and the build compares every part then.
        if said["gaveUp"] in ("no", "nothing-changed") and not same:
            return ["the partial run came to its end and was not compared with the build"]
        if said["gaveUp"] not in ("no", "too-many", "nothing-changed") and said["gaveUp"] not in gives_up:
            return [f"the partial run gave up: {said['gaveUp']}"]
        return []

    def skip_problem(self, tag, log, gives_up=()):
        """What is wrong with a warm build that may leave out the parts of the program that the edit does not concern (--facts skip).

        Such a build says `FACTS skipped=1`, or `skipped=0` with the reason for which it made everything. A build that made everything shows nothing
        of the skipping, so it is a fault of the case, unless the reason is that the edit reaches more than half of the program (`too-many`) or the
        case names it. A build that ended early, or one of settings that keep no facts, says neither."""
        name = f"{os.path.basename(self.folder)} {tag}"
        found = re.search(r"^FACTS skipped=([01])(?: reason=(\S+))?", log, re.M)
        if not found:
            if (parse_counters(log) or {}).get("endedAt") in ("check1", "check2"):
                SKIPS.append((name, "ended-early"))
                return []
            if re.search(r"^FACTS written=0", log, re.M):
                SKIPS.append((name, "no-facts"))
                return []
            return ["the build did not say whether it left work out"]
        reason = "skipped" if found[1] == "1" else found[2]
        SKIPS.append((name, reason))
        if facts_reasons.unlisted(log):
            return [f"the build made everything for a reason that the list does not have: {reason} (stored-facts.md, CGEN_133)"]
        if found[1] == "1" or reason == "too-many" or reason in gives_up:
            return []
        return [f"the build made everything: {reason}"]

    def keep(self):
        """Puts a copy of the caches aside, for `restore`."""
        shutil.copytree(os.path.join(self.warm_dir, "eco-stuff"), self.kept)

    def restore(self):
        """Puts back the caches of `keep`."""
        store = os.path.join(self.warm_dir, "eco-stuff")
        shutil.rmtree(store)
        shutil.copytree(self.kept, store)

    def remove(self):
        shutil.rmtree(self.folder)


def store_entries(folder):
    """What the fragment cache under `folder` has that is found by a key or a hash of what it is: path under the cache -> content, for the records of
    units and of the type descriptor pool, the parts of the facts, and the fragments. The state file, the index, the kept output and the manifests are
    found by the name of the entry point, and other checks compare them."""
    found = {}
    for where, _, names in os.walk(os.path.join(folder, "eco-stuff")):
        for name in names:
            path = os.path.join(where, name)
            if name.endswith(".mlirbc") and os.path.basename(os.path.dirname(os.path.dirname(path))) == "frag":
                with open(path, "rb") as f:
                    found["frag/" + name] = f.read()
            elif name.endswith(".ecuk"):
                with open(path, "rb") as f:
                    data = f.read()
                if data[:4] == b"ECUK" and int.from_bytes(data[8:12], "little") in (1, 5, 6):
                    found["key/" + name] = data
    return found


def store_problem(warm_dir, clean_dir):
    """What the caches of a clean build have that the caches of the warm build have not, or have otherwise. The warm caches may have more: what an earlier
    build left and no sweep has taken yet."""
    warm, clean = store_entries(warm_dir), store_entries(clean_dir)
    missing = sorted(name for name in clean if name not in warm)
    other = sorted(name for name in clean if name in warm and warm[name] != clean[name])
    said = []
    if missing:
        said.append(f"the caches lack {len(missing)} of the {len(clean)} entries of a clean build: {', '.join(missing[:4])}")
    if other:
        said.append(f"{len(other)} entries of the caches are not those of a clean build: {', '.join(other[:4])}")
    return said


def failure_problem(warm, clean):
    """What is wrong with two builds that should fail alike."""
    for what, build in (("clean", clean), ("warm", warm)):
        if build.data is not None:
            return [f"the {what} build should fail, and it wrote {len(build.data)} bytes"]
    messages = [error_text(build.log) for build in (warm, clean)]
    return [] if messages[0] == messages[1] else [f"the builds fail otherwise; warm: {messages[0][-300:]!r}, clean: {messages[1][-300:]!r}"]


def error_text(log):
    """The exit code and the message in a failed build's log, without the statistics."""
    code, _, rest = log.partition("\n")
    found = re.search(r"^-- .*", rest.split("[gc-stats]")[0], re.M | re.S)
    return code + "\n" + (found.group(0).strip() if found else "no message")


def failure(log):
    """The part of a failed build's log that says why: the lines before the statistics of the garbage collector."""
    head = log.split("[gc-stats]")[0].strip()
    return head[:80].splitlines()[0] + " ... " + head[-600:]


# --- the summary of the counters --------------------------------------------


def counters_summary(counters):
    """One line about the counters of all warm builds."""
    seen = [c for c in counters if c is not None]
    if not seen:
        return f"counters: none of {len(counters)} warm builds printed an INCREMENTAL-STATS line"
    parts = []
    for key in ("endedAt", "fallback", "descriptorPool"):
        counts = {}
        for c in seen:
            counts[str(c.get(key, "missing"))] = counts.get(str(c.get(key, "missing")), 0) + 1
        parts.append(f"{key} " + ", ".join(f"{k}: {n}" for k, n in sorted(counts.items())))
    if FACTS:
        parts.append(f"builds without facts: {len(WITHOUT_FACTS)}, asks without a place: {PLACELESS[0]}, asks of no table: {PLACELESS[1]}")
    if PREDICTIONS:
        made = [said for _, said in PREDICTIONS if said["predicted"] == "1"]
        count = lambda field: sum(int(said[field]) for said in made)
        reasons, gave_up = {}, {}
        for said in made:
            gave_up[said["gaveUp"]] = gave_up.get(said["gaveUp"], 0) + 1
            for reason in said["why"].split(","):
                if reason != "none":
                    name, n = reason.split(":")
                    reasons[name] = reasons.get(name, 0) + int(n)
        parts.append(f"predictions: {len(made)}, parts predicted {count('parts')}, changed {count('changed')}, of {count('of')}, "
                     f"predicted all: {sum(said['parts'] == said['of'] for said in made)}, predicted more than changed: {sum(said['parts'] != said['changed'] for said in made)}, "
                     f"gave up {dict(sorted(gave_up.items()))}, why {dict(sorted(reasons.items()))}")
    if PARTIALS:
        gave_up, rounds = {}, {}
        for _, said, _ in PARTIALS:
            gave_up[said["gaveUp"]] = gave_up.get(said["gaveUp"], 0) + 1
            if said["gaveUp"] == "no":
                rounds[said["rounds"]] = rounds.get(said["rounds"], 0) + 1
        def total(field):
            # `predicted=none` stands on the line of a run whose prediction from the facts of the build did not come to an end.
            return sum(int(said[field]) for _, said, _ in PARTIALS if said.get(field, "none").isdigit())

        other = [f"{name}: only here {said['onlyHereParts']}, only predicted {said['onlyPredictedParts']}" for name, said, _ in PARTIALS
                 if said.get("onlyHere", "0") != "0" or said.get("onlyPredicted", "0") != "0"]
        parts.append(f"partial runs: {len(PARTIALS)}, compared with the build and the same: {sum(same for _, _, same in PARTIALS)}, "
                     f"ended {dict(sorted(gave_up.items()))}, rounds of those that came to their end {dict(sorted(rounds.items()))}, "
                     f"parts joined {total('partialJoined')}, predicted from the facts of the build {total('predicted')}, in both {total('both')}, "
                     f"in the same round {total('sameRound')}, later here {total('laterHere')}, earlier here {total('earlierHere')}, "
                     f"only here {total('onlyHere')}, only predicted {total('onlyPredicted')}"
                     + ("".join("\n    joined otherwise: " + line for line in other[:40]))
                     + ("".join(f"\n    gave up: {name}: {said['gaveUp']}" for name, said, _ in PARTIALS if said["gaveUp"] != "no")))
    if SKIPS:
        said = {}
        for _, reason in SKIPS:
            said[reason] = said.get(reason, 0) + 1
        parts.append(f"builds that may leave work out: {len(SKIPS)}, {dict(sorted(said.items()))}"
                     + "".join(f"\n    made everything: {name}: {reason}" for name, reason in SKIPS if reason not in ("skipped", "ended-early"))[:6000])
    return f"counters: {len(seen)} of {len(counters)} warm builds; " + "; ".join(parts)
