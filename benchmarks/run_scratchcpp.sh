#!/bin/sh
# Build and run the math benchmark with scratchcpp.
#
#   ./benchmarks/run_scratchcpp.sh
#
# The generated program needs C++20 (coroutines).  Override the compiler with
# CXX=clang++ if you like.
set -e
cd "$(dirname "$0")/.."

CXX=${CXX:-c++}
CXXFLAGS=${CXXFLAGS:--O2 -pthread}
make bin/ir2cpp >/dev/null

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

./bin/ir2cpp benchmarks/math_bench.ir "$tmp/math_bench.cpp"
# shellcheck disable=SC2086
"$CXX" -std=c++20 $CXXFLAGS "$tmp/math_bench.cpp" -o "$tmp/math_bench"
exec "$tmp/math_bench" --say --dump
