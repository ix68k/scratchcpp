# Using scratchcpp

scratchcpp turns a Scratch 3 project into a standalone C++20 program. It also
converts projects to and from a readable textual IR, so the same toolchain can be
used for inspection, scripting, and tests. See [IR.md](IR.md) for the IR format.

```
s2ir     Scratch .sb3 / project.json  ->  IR (text)
ir2s     IR                           ->  Scratch .sb3
ir2cpp   IR                           ->  self-contained C++20 source
```

## 1. Requirements

* A C++17 compiler for the tools (`g++` 9+ is known to work).
* `nlohmann/json` headers and `zlib`.
* For graphics builds: SDL2, OpenGL, `pkg-config`.
* For embedding artwork at generation time: ImageMagick (`convert`/`identify` or
  `magick`). SVGs with embedded images also need `rsvg-convert`.

Debian/Ubuntu:

```bash
sudo apt install g++ make nlohmann-json3-dev zlib1g-dev
# graphics + asset generation:
sudo apt install libsdl2-dev libgl1-mesa-dev pkg-config imagemagick librsvg2-bin
```

Fedora:

```bash
sudo dnf install gcc-c++ make nlohmann-json-devel zlib-devel
sudo dnf install SDL2-devel mesa-libGL-devel pkgconf imagemagick librsvg2-tools
```

Arch:

```bash
sudo pacman -S base-devel nlohmann-json zlib sdl2 mesa pkgconf imagemagick librsvg
```

If the JSON headers are in an unusual place: `make CPPFLAGS=-I/path/containing/nlohmann`.

## 2. Build the tools

```bash
make            # builds bin/s2ir, bin/ir2s, bin/ir2cpp
make test       # round-trips every project in tests/
make test-ir2cpp# generates, compiles and runs every test project headless
make benchmark  # math benchmark (see benchmarks/README.md)
make clean
```

CMake is also supported; open `CMakeLists.txt` (Qt Creator instructions are in the
file) or run:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
```

## 3. Convert a project

```bash
# .sb3 / project.json -> IR folder with project.ir + assets/
bin/s2ir game.sb3 myproject

# IR folder -> a new .sb3 (assets included)
bin/ir2s myproject game2.sb3

# IR folder -> one C++20 file
bin/ir2cpp myproject out.cpp
```

Every tool also accepts a bare `.ir` file:

```bash
bin/s2ir game.sb3 game.ir          # writes only the IR text
bin/ir2s game.ir game.sb3          # assets are looked for in ./assets or next to it
bin/ir2cpp game.ir out.cpp
```

`s2ir` recognizes the input by contents, not by extension, so a plain
`project.json` (and an `assets/` folder next to it) works too. `ir2s` writes
placeholder costumes/sounds for files it cannot find; `--assets PATH` points it at
a folder or the original `.sb3`:

```bash
bin/ir2s game.ir game.sb3 --assets game.sb3
```

The project folder layout is:

```
myproject/
  project.ir
  assets/
    <costume and sound files named in the IR>
```

## 4. Build the generated program

Headless (no SDL/OpenGL; pen blocks do nothing, sounds are silent):

```bash
c++ -std=c++20 -O2 -pthread out.cpp -o myproject
./myproject
```

Graphics (SDL2 + OpenGL):

```bash
c++ -std=c++20 -O2 -pthread -DSCRATCHCPP_GRAPHICS \
    $(pkg-config --cflags sdl2 gl) out.cpp -o myproject \
    $(pkg-config --libs sdl2 gl) -lz
./myproject
```

The generated file embeds the runtime and all costume pixels; it does not read
the project folder at run time. Compiler flags can be passed through
`CXXFLAGS` when using the benchmark script, e.g.
`CXXFLAGS="-O3 -march=native -DNDEBUG -fno-rtti -fno-math-errno"`.

## 5. Running a generated program

```text
./myproject                         green flag, run until no scripts remain
./myproject --seconds 5             stop after 5 s of wall time
./myproject --frames 600            stop after 600 frames
./myproject --fps 30                frame rate (default 60)
./myproject --turbo                 Scratch turbo mode (loops can run multiple times per frame)
./myproject --warp                  every loop runs without screen refresh (maximum speed)
./myproject --dump                  print final variables and lists
./myproject --say                   print say/think bubbles to stdout
./myproject --stats                 print frame/pass/thread counters to stderr
./myproject --key space             hold a key at startup (repeatable)
./myproject --mouse X Y             initial mouse position
./myproject --mouse-down            start with the mouse button down
./myproject --no-input              answer "" for ask and wait instead of reading stdin
./myproject --language CODE         viewer-language reporter (default en)
./myproject --stage-size 660x360    override the logical stage size
./myproject --seed 42               seed the random generator
./myproject --graphics              open the SDL2/OpenGL window (graphics build)
./myproject --headless              disable graphics (graphics build)
./myproject --pointerlock           lock/hide the cursor; mouse x/y report motion
./myproject --no-stamp-triangles    use the exact pen rasterizer for stamps
./myproject --stamp-overlap PX      overlap stamps by PX stage units
./myproject --no-green-flag         do not start whenFlag scripts
./myproject --help                  usage
```

`--turbo` and `--warp` are the modes to use when measuring raw computation.
`defineWarp` ("run without screen refresh") is always honored.

### Window controls (graphics build)

| Key | Action |
|---|---|
| F5 | green flag / restart |
| F6 | pause / resume |
| F7 | stop all scripts (like the stop sign) |
| F8 or F10 | settings menu |
| Up / Down, Enter / Space | select and toggle settings |
| Esc | close the settings menu |
| Ctrl+C | copy the list monitor under the cursor |
| Ctrl+V | paste into `ask and wait` |

The settings menu toggles pointer lock and the stamp-triangle fast path. Pointer
lock can also be enabled with `--pointerlock`.

### Monitors, ask, clipboard

* Variable and list monitors are drawn on the stage; `show variable` / `hide
  variable` (and list equivalents) toggle them.
* Slider monitors can be clicked and dragged.
* `ask and wait` shows an on-screen prompt in graphics builds (Enter submits,
  Backspace edits, Ctrl+V pastes). Headless builds read a line from stdin;
  `--no-input` returns `""`.
* Clicking or right-clicking a list monitor (or hovering it and pressing Ctrl+C)
  copies all items to the clipboard. This matches save-code projects.

## 6. Graphics notes

The renderer draws backdrop and costume textures, sprite transforms and layers,
and a persistent OpenGL framebuffer for pen strokes and stamps. Pen strokes are
batched; thin strokes use `GL_LINES`, wide strokes use a round-cap shader, and
consecutive stamps keep the pen framebuffer bound. Whirl, fisheye, ghost, color,
and brightness use a fragment shader that mirrors `scratch-render`; if the shader
cannot compile, the runtime falls back to the slower exact rasterizer
(`--no-stamp-triangles` forces the fallback).

The Scratch Benchmark project is detected and defaults to 240 fps (an explicit
`--fps` wins). Its score is based on integer milliseconds, so sub-millisecond
workloads saturate the timer and read as very large numbers; use it for relative
comparisons, not as a wall-clock rate.

The GPU pen framebuffer is sized to the logical stage and displayed at the window
size. Thin (1-texel) pen outlines skip line smoothing so pixel-art outlines stay
hard; wide strokes use the antialiased round-cap shader. Because the framebuffer
is magnified to the window, very thin strokes can still look soft or show a
lighter edge against a light backdrop. Small gaps between adjacent stamps or
triangle faces can likewise show the backdrop; `--stamp-overlap` and the settings
menu's stamp mode can tune them. These are rendering trade-offs, not script
errors.

## 7. What works and what does not

Implemented: most Scratch 3 blocks (see the block table in [IR.md](IR.md)),
variables/lists and monitors, custom blocks including warp, clones, broadcasts,
`wait`/glides/timer hats, pen including stamps, sprite effects, sounds as timed
silence/duration, keyboard and mouse input, `ask and wait`, list clipboard
export, and the TurboWarp-style stage-size/pointer-lock options.

Known limitations:

* `touching` uses costume bounding boxes; `touching color` and
  `color is touching color` are not implemented.
* Audio is not rendered; `play sound until done` still waits for the sound's
  duration using its sample count/rate and pitch effect.
* `if on edge, bounce` uses the stage rectangle, not costume bounds.
* Size changes are capped at a large safety limit (1e7 %) instead of Scratch's
  costume-relative clamp. This matches TurboWarp with fencing disabled.
* Speech bubbles, drag-and-drop sprites, video, and text-to-speech are incomplete.
* Cloud variables and cloud lists have no network backend.
* Unknown Scratch opcodes fail conversion; unknown top-level blocks are skipped
  with a warning.
* Comments, editor script positions, and some stage settings are not preserved by
  the IR (see [IR.md](IR.md)).

Headless mode deliberately uses safe values for pixel-dependent blocks: pen does
nothing, sounds are silent, and events are not live (use `--key`/`--mouse` at
startup). See the notes in [IR.md](IR.md) and the runtime source for details.

## 8. Testing and comparing

```bash
make test          # s2ir -> ir2s -> s2ir round trips
make test-ir2cpp   # every test project becomes a compiled, running program
make benchmark     # arithmetic benchmark; checksum must be 997896.7714622281
```

`tools/vmrun.js` runs a project in the real Scratch VM (`npm install scratch-vm`
first) to compare variable values against `./myproject --dump`.

The Scratch Benchmark can be reproduced from `bench/`:

```bash
bin/ir2cpp bench bench.cpp
c++ -std=c++20 -O2 -march=native -mtune=native -ffp-contract=off \
    -DNDEBUG -fno-rtti -fno-math-errno -pthread -DSCRATCHCPP_GRAPHICS \
    $(pkg-config --cflags sdl2 gl) bench.cpp -o cppbench \
    $(pkg-config --libs sdl2 gl) -lz
./cppbench
```

Click **Run Benchmark** and read the Results screen. See `bench/README.md` for
the score breakdown and caveats.

## 9. Troubleshooting

* **“ImageMagick not found” / blank costumes** — install ImageMagick and
  `librsvg2-bin`, or supply a project folder whose `assets/` files already exist.
  `ir2s` can generate placeholders with `--assets`.
* **`ir2cpp` says an opcode/block is unknown** — the project uses an unsupported
  extension or a very new block. The error names the block and sprite.
* **The window opens but the project does not start** — check `--no-green-flag`;
  otherwise the project may rely on a click (`when clicked`) or an `ask`.
* **No graphics / linker errors** — compile with `-DSCRATCHCPP_GRAPHICS` and pass
  the SDL2/GL flags from `pkg-config` exactly as in section 4.
* **Slow or vsync-pinned rendering** — the runtime disables vsync and paces
  frames itself; use a graphics build for visuals and the headless build for raw
  benchmarks. The `--fps` flag controls the cap.
* **Large projects** — generated `.cpp` files can be tens of MB (costume pixels
  are embedded). Compile with at least `-O2`; the runtime uses C++20 coroutines.
* **Missing `nlohmann/json.hpp`** — install the development package or pass
  `make CPPFLAGS=-I...`.

## 10. Repository layout

```
common/     IR structs/printer/parser, block table, zip reader, project bundle
s2ir/       Scratch JSON/.sb3 -> IR
ir2s/       IR -> Scratch JSON/.sb3
ir2cpp/     IR -> C++20 (codegen + embedded runtime_src.h)
tests/      round-trip and generated-program tests
benchmarks/ math benchmark
bench/      Scratch Benchmark project folder
examples/   small graphics demo
tools/      helper scripts (VM comparison)
docs/       this documentation and the IR specification
```

## 11. License

MIT. See `LICENSE`.
