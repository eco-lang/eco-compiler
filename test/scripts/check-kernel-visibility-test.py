#!/usr/bin/env python3
"""Tests check-kernel-visibility.py: as they are the tables must pass, and each change below, made to a copy of the tables ("v")
or of the inventory ("i"), must make it fail with the text given.

usage: check-kernel-visibility-test.py ROOT
"""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = sys.argv[1]
FILES = {"v": f"{ROOT}/compiler/src/Compiler/IR/Kernel/Visibility.elm", "i": f"{ROOT}/compiler/kernel-inventory.csv"}
CASES = [  # what, file, old text, new text, text that must be in the output
    ("manager forgotten", "v", '( "elm/browser:Browser.Events", [] )\n        , ', "", "elm/browser:Browser.Events is an effect module without an entry"),
    ("C++ manager forgotten", "v", '\n        , -- system-kernel/src/eco-system/WebSocket/WsManager.cpp\n          ( "eco/system:WebSocket", [ ( "eco/system:WebSocket", "MySub" ) ] )', "", "reads and builds at least MySub"),
    ("C++ manager said to be empty", "v", '[ ( "eco/system:WebSocket", "MySub" ) ]', "[]", "eco/system:WebSocket: the entry leaves out MySub"),
    ("half an entry", "v", '[ ( "eco/system:System", "MyCmd" ), ( "eco/system:System", "MySub" ) ]', '[ ( "eco/system:System", "MyCmd" ) ]', "eco/system:System: the entry leaves out MySub"),
    ("type without a fixed form", "v", '    , ( "eco/system:WebSocket", "MySub" )\n    , ( "elm/bytes', '    , ( "elm/bytes', "names the type eco/system:WebSocket.MySub, which may still get a short form"),
    ("kernel function forgotten", "v", '"percentDecode"', '"percentDecodeX"', "the kernel function Url.percentDecode has no entry"),
    ("JavaScript-only function forgotten", "v", '( "Socket", "holdDatagram" )', '( "Socket", "holdDatagramX" )', "the kernel function Socket.holdDatagram has no entry"),
    ("Maybe without a payload", "v", '( ( "Tls", "info" ), [ "String" ] )', '( ( "Tls", "infoX" ), [ "String" ] )', "Tls.info names Maybe, but not which"),
    ("payload without an agreed form", "v", '( ( "Tls", "info" ), [ "String" ] )', '( ( "Tls", "info" ), [ "List String" ] )', "nobody has said which form Maybe List String has"),
    ("new manager in a package", "i", "elm/random,1.0.0,manager,Random,MyCmd,", "elm/random,1.0.0,manager,Random,MyCmd,\nelm/random,1.0.0,manager,Random.More,MyCmd,", "elm/random:Random.More is an effect module without an entry"),
]
text = {k: open(path, encoding="utf-8").read() for k, path in FILES.items()}
bad = 0
for what, file, old, new, want in [("nothing changed", "v", "", "", "kernel-visibility: ok")] + CASES:
    if old not in text[file]:
        print(f"BAD  {what}: the text to change is not in {FILES[file]}")
        bad += 1
        continue
    with tempfile.TemporaryDirectory() as folder:
        for k in text:
            with open(os.path.join(folder, k), "w", encoding="utf-8") as f:
                f.write(text[k].replace(old, new, 1) if old and k == file else text[k])
        run = subprocess.run(
            [sys.executable, f"{HERE}/check-kernel-visibility.py", ROOT, "--visibility", os.path.join(folder, "v"), "--inventory", os.path.join(folder, "i")],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if want in run.stdout and (run.returncode == 0) == (not old):
        print(f"ok   {what}")
    else:
        print(f"BAD  {what}: exit {run.returncode}, wanted: {want}\n{run.stdout[-600:]}")
        bad += 1
sys.exit(bool(bad))
