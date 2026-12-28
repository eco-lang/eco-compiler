#!/bin/bash
# a stand-in for LLVM's `not`
want=""; case "$1" in --status=*) want=${1#--status=}; shift;; --crash) shift;; esac
"$@"; rc=$?
if [ -n "$want" ]; then [ $rc -eq $want ]; else [ $rc -ne 0 ]; fi
