#!/usr/bin/env python3
"""drive.py: plays the supervisor's side of the eco-test worker protocol, for tests of the worker alone.

plans/eco-0.3.0-elm-explorations-10-eco-test-package-and-worker.md (the worker) and eco-test/src/ResultFrames.hpp,
eco-test/src/Slot.hpp (the protocol, the frames, the slot). Plan 11's supervisor does this for real; this script
exists so that the worker can be tested on every backend without it.

    drive.py --dir <results dir> [options] -- <worker command...>

It creates the slot file (zeroed, with magic and version), starts the worker with stdin/stdout pipes and stderr to
<dir>/stderr-0.txt, sends the config line, reads `ready`, then sends the commands: by default every queued id in
`run` commands of --chunk ids (the plain range, then each queued suite), then `stop`. With --commands the commands
are given ("run 0 3;labels 2;resume 4 1"; `stop` is added unless --eof, which closes stdin instead). It checks each
`done` against the result file, decodes every frame, and prints one JSON object: the ready line, the exit status,
the counts, the records (with --records), the labels frames, the slot after the run, the worker's peak RSS
(getrusage of the child) and the tail of its stderr.

A worker that retires (`retire`, JVM after a stack overflow) is replaced as plan 11's supervisor does it: a new
worker (results-1.bin, log-1.txt, ...) gets `resume` for the rest of the retired test and `run` for the rest of the
command. Counts and records cover every worker's files.

Exit status: 0 when the protocol was followed (whatever the tests did), 1 when it was not (a bad line, a `done`
whose byte count does not match the file, a frame that does not decode, an unexpected exit). With
--expect-crash a worker that dies holding a command is the expected outcome.
"""

import argparse
import json
import mmap
import os
import resource
import struct
import subprocess
import sys
import time

MARK = b"\x1eET1 "
FRAME_HEADER = 48
FRAME_MAGIC = 0xE7
KINDS = {1: "PassRun", 2: "Record", 3: "Labels", 4: "RangeDone", 5: "Pass"}
SLOT_BYTES = 4096
SLOT_MAGIC = 0x31535445
PHASES = {0: "idle", 1: "building", 2: "running", 3: "reporting"}


def decode_frames(data):
    """Decodes the complete frames of `data`; returns (frames, consumed bytes, error or None)."""
    frames = []
    at = 0
    while len(data) - at >= FRAME_HEADER:
        magic, kind, _r, plen, fid, sub, _r2, dur, loff, lbytes = struct.unpack_from("<BBHIqIIQQQ", data, at)
        if magic != FRAME_MAGIC or kind not in KINDS:
            return frames, at, "bad frame header at byte %d" % at
        if len(data) - at - FRAME_HEADER < plen:
            break
        payload = data[at + FRAME_HEADER: at + FRAME_HEADER + plen]
        frames.append({"kind": KINDS[kind], "id": fid, "sub": sub, "durationNs": dur,
                       "logOffset": loff, "logBytes": lbytes, "payload": payload})
        at += FRAME_HEADER + plen
    return frames, at, None


def read_slot(path):
    with open(path, "r+b") as f:
        m = mmap.mmap(f.fileno(), SLOT_BYTES)
        try:
            for _ in range(100000):
                s1 = struct.unpack_from("<Q", m, 8)[0]
                if s1 & 1:
                    continue
                fid, sub, phase, started, logstart = struct.unpack_from("<qiIQQ", m, 16)
                if struct.unpack_from("<Q", m, 8)[0] == s1:
                    return {"seq": s1, "id": fid, "sub": sub, "phase": PHASES.get(phase, phase),
                            "testsStarted": started, "logStart": logstart}
            return {"torn": True}
        finally:
            m.close()


class ProtocolError(Exception):
    pass


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dir", required=True)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--fuzz", type=int, default=100)
    ap.add_argument("--filter", default=None)
    ap.add_argument("--report", default="consoleNoColor")
    ap.add_argument("--verbosity", type=int, default=0)
    ap.add_argument("--record-all", action="store_true")
    ap.add_argument("--chunk", type=int, default=1000)
    ap.add_argument("--commands", default=None, help="';'-separated commands instead of running every queued id")
    ap.add_argument("--eof", action="store_true", help="close stdin instead of sending stop")
    ap.add_argument("--no-slot", action="store_true", help="give the worker no slot (\"slot\":\"\")")
    ap.add_argument("--records", action="store_true", help="print every record and label frame")
    ap.add_argument("--expect-crash", action="store_true")
    ap.add_argument("--timeout", type=float, default=600.0)
    ap.add_argument("worker", nargs=argparse.REMAINDER)
    args = ap.parse_args()
    cmd = args.worker[1:] if args.worker and args.worker[0] == "--" else args.worker
    if not cmd:
        ap.error("no worker command after --")

    os.makedirs(args.dir, exist_ok=True)
    slot_path = os.path.join(args.dir, "slot-0")
    with open(slot_path, "wb") as f:
        f.write(struct.pack("<II", SLOT_MAGIC, 1) + bytes(SLOT_BYTES - 8))

    out = {"command": cmd, "ready": None, "done": [], "noise": [], "errors": [], "workers": []}
    started = time.monotonic()
    holding = None
    sessions = []   # one per worker process: its files and its exit

    class Session:
        def __init__(self, index):
            self.index = index
            self.results_path = os.path.join(args.dir, "results-%d.bin" % index)
            self.log_path = os.path.join(args.dir, "log-%d.txt" % index)
            self.stderr_path = os.path.join(args.dir, "stderr-%d.txt" % index)
            for p in (self.results_path, self.log_path):
                if os.path.exists(p):
                    os.remove(p)
            self.err_file = open(self.stderr_path, "wb")
            self.proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.err_file)
            self.done_bytes = 0
            self.rc = None

        def config(self):
            return {"version": 1, "worker": self.index, "seed": args.seed, "fuzz": args.fuzz, "filter": args.filter,
                    "report": args.report, "verbosity": args.verbosity, "recordAll": args.record_all,
                    "results": os.path.abspath(self.results_path), "log": os.path.abspath(self.log_path),
                    "slot": "" if args.no_slot else os.path.abspath(slot_path)}

        def send(self, line):
            self.proc.stdin.write((line + "\n").encode())
            self.proc.stdin.flush()

        def read_protocol(self):
            """The next protocol line (without the marker), or None at end of output. Other lines are noise."""
            while True:
                raw = self.proc.stdout.readline()
                if not raw:
                    return None
                if raw.startswith(MARK):
                    return raw[len(MARK):].rstrip(b"\n").decode("utf-8")
                out["noise"].append(raw.decode("utf-8", "replace").rstrip("\n"))

        def check_bytes(self, rbytes, lbytes):
            size = os.path.getsize(self.results_path)
            if size < rbytes:
                raise ProtocolError("worker %d says %d result bytes, the file has %d" % (self.index, rbytes, size))
            if os.path.getsize(self.log_path) < lbytes:
                raise ProtocolError("worker %d says %d log bytes, the file has %d"
                                    % (self.index, lbytes, os.path.getsize(self.log_path)))
            with open(self.results_path, "rb") as f:
                data = f.read(rbytes)
            frames, consumed, error = decode_frames(data)
            if error or consumed != rbytes:
                raise ProtocolError("frames up to the offset do not decode exactly (%s, %d of %d)"
                                    % (error, consumed, rbytes))
            return frames

        def check_done(self, line):
            parts = line.split(" ")
            if len(parts) != 4 or parts[0] != "done":
                raise ProtocolError("expected done, got %r" % line)
            end, rbytes, lbytes = int(parts[1]), int(parts[2]), int(parts[3])
            self.check_bytes(rbytes, lbytes)
            self.done_bytes = rbytes
            out["done"].append([end, rbytes, lbytes])

        def finish(self):
            try:
                self.proc.stdin.close()
            except Exception:
                pass
            try:
                self.proc.wait(timeout=args.timeout)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
                out["errors"].append("worker %d timed out" % self.index)
            self.err_file.close()
            self.rc = self.proc.returncode

    def start_worker():
        w = Session(len(sessions))
        sessions.append(w)
        w.send(json.dumps(w.config()))
        line = w.read_protocol()
        if line is None:
            raise ProtocolError("worker %d ended before ready" % w.index)
        if not line.startswith("ready "):
            raise ProtocolError("expected ready, got %r" % line)
        _, count, table = line.split(" ", 2)
        ready = {"count": int(count), "table": json.loads(table)}
        if out["ready"] is None:
            out["ready"] = ready
        elif ready != out["ready"]:
            raise ProtocolError("worker %d announced %r, the first %r" % (w.index, ready, out["ready"]))
        return w

    def rest_after_retire(w, command, retire_line):
        """The commands that finish `command` after worker `w` retired: the frames since its last `done` say how
        far it got (a supervisor's requeue, plan 11)."""
        parts = retire_line.split(" ")
        if len(parts) != 3:
            raise ProtocolError("bad retire line %r" % retire_line)
        frames = w.check_bytes(int(parts[1]), int(parts[2]))
        at, last = 0, None
        for f in frames:
            at += FRAME_HEADER + len(f["payload"])
            if at <= w.done_bytes or f["kind"] not in ("PassRun", "Pass", "Record"):
                continue
            if f["kind"] == "PassRun":
                n, _ = struct.unpack("<QQ", f["payload"])
                last = (f["id"] + n - 1, 0)
            else:
                last = (f["id"], f["sub"])
        words = command.split()
        if words[0] == "run":
            a, b = int(words[1]), int(words[2])
        else:
            a, b = int(words[1]), int(words[1]) + 1
        if last is None:
            raise ProtocolError("worker %d retired before writing a result of %r" % (w.index, command))
        rest = ["resume %d %d" % (last[0], last[1] + 1)]
        if last[0] + 1 < b:
            rest.append("run %d %d" % (last[0] + 1, b))
        return rest

    try:
        w = start_worker()
        ready = out["ready"]
        if args.commands is not None:
            commands = [c.strip() for c in args.commands.split(";") if c.strip()]
        else:
            commands = []
            ranges = [(0, ready["table"].get("plain", 0))]
            ranges += [(s["first"], s["first"] + s["size"]) for s in ready["table"].get("suites", []) if s["queued"]]
            for a, b in ranges:
                for c in range(a, b, args.chunk):
                    commands.append("run %d %d" % (c, min(b, c + args.chunk)))
        while commands:
            c = commands.pop(0)
            holding = c
            w.send(c)
            line = w.read_protocol()
            if line is None:
                break
            if line.startswith("retire "):
                out.setdefault("retired", []).append(line)
                commands[0:0] = rest_after_retire(w, c, line)
                w.finish()
                if w.rc != 0:
                    raise ProtocolError("worker %d retired with exit %s" % (w.index, w.rc))
                holding = None
                w = start_worker()
                continue
            w.check_done(line)
            holding = None
        if holding is None:
            if args.eof:
                w.proc.stdin.close()
            else:
                w.send("stop")
            trailing = w.read_protocol()
            if trailing is not None:
                raise ProtocolError("unexpected line after the last command: %r" % trailing)
    except (ProtocolError, BrokenPipeError) as e:
        out["errors"].append(str(e))
    finally:
        for s_ in sessions:
            if s_.rc is None:
                s_.finish()

    out["seconds"] = round(time.monotonic() - started, 3)
    rc = sessions[-1].rc if sessions else -1
    out["exit"] = rc if rc >= 0 else None
    out["signal"] = -rc if rc < 0 else None
    out["workers"] = [{"exit": s_.rc} for s_ in sessions]
    out["maxrssKiB"] = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
    out["crashedHolding"] = holding
    if not args.no_slot:
        out["slot"] = read_slot(slot_path)

    counts = {"pass": 0, "fail": 0, "todo": 0, "records": 0, "passRunFrames": 0, "filtered": 0,
              "rangeResults": 0, "rangeDone": 0}
    records, labels = [], []
    out["resultBytes"] = 0
    out["readableBytes"] = 0
    out["logBytes"] = 0
    for s_ in sessions:
        data = open(s_.results_path, "rb").read() if os.path.exists(s_.results_path) else b""
        frames, consumed, error = decode_frames(data)
        if error:
            out["errors"].append("worker %d: %s" % (s_.index, error))
        out["resultBytes"] += len(data)
        out["readableBytes"] += consumed
        logs = open(s_.log_path, "rb").read() if os.path.exists(s_.log_path) else b""
        out["logBytes"] += len(logs)
        for f in frames:
            k = f["kind"]
            if k == "PassRun":
                n, _dsum = struct.unpack("<QQ", f["payload"])
                counts["pass"] += n
                counts["passRunFrames"] += 1
            elif k == "Pass":
                counts["pass"] += 1
            elif k == "Record":
                rec = json.loads(f["payload"].decode("utf-8"))
                counts["records"] += 1
                if rec["status"] == "pass":
                    counts["pass"] += 1
                if rec["failed"]:
                    counts["fail"] += 1
                if rec["todo"]:
                    counts["todo"] += 1
                rec["_worker"], rec["_id"], rec["_sub"] = s_.index, f["id"], f["sub"]
                rec["_log"] = logs[f["logOffset"]: f["logOffset"] + f["logBytes"]].decode("utf-8", "replace")
                records.append(rec)
            elif k == "Labels":
                labels.append({"id": f["id"], "labels": json.loads(f["payload"].decode("utf-8"))})
            elif k == "RangeDone":
                filtered, results = struct.unpack_from("<QQ", f["payload"], 0)
                hist = struct.unpack_from("<40Q", f["payload"], 16)
                if sum(hist) != results:
                    out["errors"].append("RangeDone %d: histogram sums to %d, results %d"
                                         % (f["id"], sum(hist), results))
                counts["filtered"] += filtered
                counts["rangeResults"] += results
                counts["rangeDone"] += 1
    out["counts"] = counts
    out["labels"] = labels
    if args.records:
        out["records"] = records
    else:
        out["recordSummary"] = [{"id": r["_id"], "sub": r["_sub"], "status": r["status"], "labels": r["labels"]}
                                for r in records[:50]]
    tail = ""
    for s_ in sessions:
        try:
            tail += open(s_.stderr_path, "rb").read()[-2000:].decode("utf-8", "replace")
        except OSError:
            pass
    out["stderrTail"] = tail[-2000:]

    crashed = holding is not None or rc != 0
    if crashed and not args.expect_crash:
        out["errors"].append("the worker ended unexpectedly (exit %s, holding %r)" % (rc, holding))
    if args.expect_crash and not crashed:
        out["errors"].append("expected a crash, the worker exited %s" % rc)
    json.dump(out, sys.stdout, indent=1, ensure_ascii=False)
    sys.stdout.write("\n")
    return 1 if out["errors"] else 0


if __name__ == "__main__":
    sys.exit(main())
