#!/bin/bash
# waitfor.sh FILE...: return when one of the files exists and is not empty
for i in $(seq 58); do for f in "$@"; do [ -s $f ] && echo "have $f" && exit 0; done; sleep 10; done; echo none
