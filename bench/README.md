# Scratch Benchmark

`bench/` is the Scratch Benchmark (v1.0.2) converted to the scratchcpp IR. It is a timing harness with eight workloads:

| Workload | What it stresses |
|---|---|
| PRNG | a 128-bit-style xorshift PRNG with big-number arithmetic |
| Terrain Generator | per-tile terrain interpolation, list lookups and branches |
| Raycaster | a voxel DDA ray loop |
| Quicksort | recursive quicksort over a 3,000-item list |
| List Search | `item # of list` over a large key list |
| String Parsing | splitting a large string and parsing four-digit chunks |
| Triangle Filler | pen-based triangle rasterisation |
| Pen Text Engine | the project's own text layout/rasteriser |

The project's custom blocks are warp ("run without screen refresh") blocks, so
the numbers are dominated by raw script throughput, not frame rate. The
Computation/Data/Pen category scores and the overall score are computed by the
project itself and shown on its Results screen.

## Running it

```bash
cd ..
make
bin/ir2cpp bench bench.cpp

c++ -std=c++20 -O2 -march=native -mtune=native -ffp-contract=off \
    -DNDEBUG -fno-rtti -fno-math-errno -pthread -DSCRATCHCPP_GRAPHICS \
    $(pkg-config --cflags sdl2 gl) bench.cpp -o cppbench \
    $(pkg-config --libs sdl2 gl) -lz

./cppbench
```

Click **Run Benchmark** on the menu. The benchmark runs each workload for about
6 seconds and then shows the Results screen. `--seed 33` reproduces the exact
random sequence used for the results below.

The project folder also works with the standard tools; `bin/s2ir bench` and
`bin/ir2s bench` round-trip it like any other project.

## Result at the time of writing

Measured on the development machine (Mesa/Intel UHD 630, `-O2 -march=native`,
seed 33), with TurboWarp's published run on the same machine as the reference:

| Workload | scratchcpp | TurboWarp |
|---|---:|---:|
| PRNG | 626,097 | 23,425 |
| Terrain Generator | 16,146 | 46,603 |
| Raycaster | 12,362 | 13,445 |
| Quicksort | 7,031 | 6,988 |
| List Search | 17,378 | 1,372 |
| String Parsing | 3,791 | 4,722 |
| Triangle Filler | 1,406 | ~200 |
| Pen Text Engine | 2,348 | ~200 |
| **Overall** | **9,141** | **2,926** |

An earlier run without other applications competing for CPU measured **9,622**
overall. Expect a few percent of run-to-run variation.

### Reading the numbers

* PRNG and the pen workloads do sub-millisecond work per iteration. The
  benchmark measures each iteration by rounding a millisecond clock, so these
  scores saturate the timer and are not linear. Use them as "faster than" rather
  than as a precise rate.
* The benchmark runs the same `.sb3` in TurboWarp; the reference numbers above
  are the ones the project reports on this machine.
* `bench/project.ir` contains a small guard in the triangle filler
  (`repeatUntil(... gt(_guard, 200))`) that stops a degenerate random triangle
  from spiralling forever with some seeds. It does not change normal fills; the
  guard is reached only when the inward spiral would otherwise not converge.

## Why this project is a good stress test

The workloads cover the parts of a Scratch runtime that are easy to get wrong
for performance: numeric list access, large-string building, recursion, custom
block call overhead, and the pen text engine. scratchcpp's generated C++ uses
typed locals and fast calls for warp blocks, a numeric list representation, a
lazy text-list lookup index, and batched GPU pen strokes. The remaining weak
spots are the terrain generator (shared-variable alias barriers around its
per-tile height function) and string parsing (per-character `letterOf`/`join`),
which are documented in the main README.
