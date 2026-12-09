# scratchcpp

NOTE: WAS MADE USING AI

Scratch 3 projects, compiled to standalone C++20.

```
project.sb3 / project.json  --(s2ir)-->  readable IR  --(ir2cpp)-->  C++20 program
                                     \--(ir2s)-->  .sb3 again
```

No browser, no VM, no JavaScript. A generated program embeds the runtime and all
costume pixels, so it can be copied to another machine and run on its own. The
same IR can be edited by hand, diffed, round-tripped, and compiled with any normal
C++ toolchain.

## Quick start

```bash
make

# Scratch project -> project folder (project.ir + assets/)
bin/s2ir game.sb3 myproject

# project folder -> a single C++20 file
bin/ir2cpp myproject out.cpp

# headless build
c++ -std=c++20 -O2 -pthread out.cpp -o game
./game --seconds 5 --dump

# graphics build (SDL2 + OpenGL)
c++ -std=c++20 -O2 -pthread -DSCRATCHCPP_GRAPHICS \
    $(pkg-config --cflags sdl2 gl) out.cpp -o game \
    $(pkg-config --libs sdl2 gl) -lz
./game
```

There is a small pen/window smoke test in `examples/graphics_demo/`:

```bash
bin/ir2cpp examples/graphics_demo /tmp/demo.cpp
c++ -std=c++20 -O2 -pthread -DSCRATCHCPP_GRAPHICS \
    $(pkg-config --cflags sdl2 gl) /tmp/demo.cpp -o /tmp/demo \
    $(pkg-config --libs sdl2 gl) -lz
/tmp/demo
```

## Benchmarks

[The Scratch Benchmark](bench/) is included as a project folder. On the
development machine (`-O2 -march=native`, seed 33):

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

A quieter run measured **9,622** overall. The arithmetic benchmark in
`benchmarks/` is a smaller, deterministic check: its checksum must match Scratch
and TurboWarp (`997896.7714622281`).

PRNG and pen numbers are timer-saturated because their per-iteration work is
below the benchmark's 1 ms resolution; see [bench/README.md](bench/README.md) for
the caveats and methodology.

## Features

* Most Scratch 3 blocks, including custom blocks, `defineWarp` ("run without
  screen refresh"), clones, broadcasts, `wait`, glides, and timer hats.
* The pen extension with GPU-batched strokes and stamps.
* Sprite effects (whirl, fisheye, ghost, color, brightness) matching
  `scratch-render`.
* SDL2/OpenGL window, keyboard/mouse input, monitors, sliders, `ask and wait`,
  list clipboard export, pointer lock, and configurable stage sizes.
* A readable IR with a round-trip tool (`ir2s`) and a documented block table.
* A small generated runtime: no external runtime library, no network, no
  browser.
* Performance work aimed at warp-heavy projects: typed local variables, fast
  leaf calls, numeric list storage, a lazy text-list lookup index, and batched
  pen rendering.

## Documentation

* [docs/USAGE.md](docs/USAGE.md) — building, converting, running, flags,
  controls, graphics, limitations, troubleshooting.
* [docs/IR.md](docs/IR.md) — the IR format and the full block reference.
* [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — how the tools, codegen, and
  runtime fit together.
* [benchmarks/README.md](benchmarks/README.md) — the small arithmetic benchmark.
* [bench/README.md](bench/README.md) — the Scratch Benchmark setup and scores.

## Requirements

* Tools: a C++17 compiler, `nlohmann/json` headers, zlib.
* Generated programs: a C++20 compiler (coroutines).
* Graphics: SDL2, OpenGL, `pkg-config`; generation-time assets use ImageMagick
  (and `rsvg-convert` for SVGs with embedded images).

Debian/Ubuntu:

```bash
sudo apt install g++ make nlohmann-json3-dev zlib1g-dev
sudo apt install libsdl2-dev libgl1-mesa-dev pkg-config imagemagick librsvg2-bin
```

`make`, `cmake`, and `ctest` are supported. See
[docs/USAGE.md](docs/USAGE.md) for Fedora/Arch and details.

## Project layout

```
common/      IR model/printer/parser, block table, zip reader, project bundle
s2ir/        Scratch .sb3 / project.json -> IR
ir2s/        IR -> Scratch .sb3
ir2cpp/      IR -> C++20 (code generator and embedded runtime)
tests/       round-trip and generated-program tests
benchmarks/  small arithmetic benchmark
bench/       Scratch Benchmark project
examples/    graphics demo
tools/       helper scripts
docs/        usage, IR, architecture
```

## Status

This is a working, tested implementation, not a complete Scratch clone. Known
gaps include color-based touching, audio rendering, speech bubbles, video,
cloud variables, and a few editor-only settings. Headless mode deliberately uses
safe values for pixel-dependent blocks. The full list is in
[docs/USAGE.md](docs/USAGE.md#7-what-works-and-what-does-not).

## Contributing

Bug reports, project files that fail to convert, and block support are welcome.
See [CONTRIBUTING.md](CONTRIBUTING.md) for the build/test workflow and how to add
a block.

## License

MIT. See [LICENSE](LICENSE).
