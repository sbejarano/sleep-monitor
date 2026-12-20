#!/usr/bin/env bash
# Desktop test of the wrist PPG algorithm: compiles the exact block between the
# "PPG ALGORITHM BEGIN/END" markers in ../wrist_c5.ino and runs it on simulated wrist signals.
# Needs g++. Usage: ./run_tests.sh   (DBG=1 prints suspicious seconds, BM=0.45 = stronger breathing modulation)
set -euo pipefail
cd "$(dirname "$0")"
sed -n '/==== PPG ALGORITHM BEGIN/,/==== PPG ALGORITHM END/p' ../wrist_c5.ino > algo.inc
g++ -std=gnu++17 -O2 -Wall -Wextra -o ppg_harness ppg_harness.cpp
./ppg_harness
