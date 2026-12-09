# How scratchcpp works

This is a short tour of the implementation. The user-facing documentation is in
[USAGE.md](USAGE.md); the IR syntax is in [IR.md](IR.md).

## Pipeline

```
Scratch project.json/.sb3
        │  s2ir
        ▼
   IR text (project.ir + assets/)
        │  ir2cpp
        ▼
   one C++20 source file
        │  c++ -std=c++20
        ▼
   standalone executable
```

`ir2s` goes the other way (IR -> `project.json` / `.sb3`). The three tools share
`common/ir.h` (data model + printer), `common/ir_parse.h` (text -> data model),
`common/blocks.h` (one table mapping Scratch opcodes to IR names and slot types),
`common/zip_read.h`, and `common/bundle.h` (the project folder abstraction).

## IR

The IR is a lossless-enough textual representation of the project: targets,
declarations, assets, monitors, and scripts. It deliberately keeps the
number-vs-text distinction (`10` vs `"10"`), variable/list starting values, and
custom-block procedure codes. The block table is the single place to add support
for a new block; both directions and both the parser and printer use it.

See [IR.md](IR.md) for the full syntax.

## Code generation

`ir2cpp` parses the IR and emits one C++ file containing:

* the embedded runtime (`ir2cpp/runtime_src.h` as a raw string),
* one `SpriteDef` per target with declarations and costume/sound metadata,
* one coroutine per script (`script_<target>_<index>`),
* one coroutine per custom block (`proc_...`), plus optional fast/plain variants,
* an embedded base64/zlib blob for every costume's RGBA pixels and every list's
  initial items.

Costume rasterization happens at generation time (ImageMagick/SVG), so the
executable has no asset dependencies. Repeated assets are deduplicated.

### Procedures and the fast paths

Scratch custom blocks become C++20 coroutines. Three levels are used:

* **normal** — a coroutine that yields at loops and `wait` blocks.
* **plain** — for a procedure with no loops, no yielding blocks, no clone/attr
  blocks, and only plain calls. Emitted as an ordinary function returning a
  status code (0 = ok, 1 = "stop this script", 2 = stop/interrupt). This removes
  coroutine call overhead from hot leaf procedures.
* **fast** — for warp procedures (and warp-safe calls) with loops but no
  yielding blocks. Locals that are always numeric are kept in `double` shadow
  slots; the body is emitted with typed arithmetic and raw comparisons, and
  loops use `fastLoopCheck` (interrupt/warp-slice checkpoints). `stop` status is
  propagated through the call chain.

Shadow variables are flushed to `self->vars`/`rt.globals` at procedure return,
before a call if the callee can read them, and reloaded after a call if the
callee writes them. A variable that a callee can write as text is not shadowed.
This alias protocol is what lets the generated code keep shared Scratch
variables in registers without changing Scratch's observable behaviour. See
`ir2cpp/ir_to_cpp.h` (`analyzeShadows`, `finalizePlain`, `finalizeFast`) for the
current rules.

### Values and lists

`Value` is a small tagged value: number, boolean, or text. Text is refcounted
with a non-atomic intrusive pointer (the VM is single-threaded); `TextData`
nodes are recycled from a pool. Lists with only numbers are stored as
`std::vector<double>`; the first text item converts them to `std::vector<Value>`.
This keeps large numeric lists fast and memory-efficient. A lazy case-insensitive
lookup is built for text-list `item # of` searches and invalidated on writes.

Scheduling, hats, threads, clones, `wait`, warp slices, and the frame budget are
implemented in `Runtime` in `runtime_src.h`, mirroring the Scratch VM's
cooperative model.

## Graphics

The renderer is a small OpenGL 2.1 compatibility renderer (`SCRATCHCPP_GRAPHICS`):

* costume pixels are uploaded **premultiplied**; sprites are drawn with
  premultiplied-alpha blending,
* pen strokes and stamps draw into a persistent stage-sized framebuffer; thin
  strokes are batched as `GL_LINES`, wide strokes use a round-cap fragment
  shader, and the pen surface is composited with premultiplied "over",
* sprite effects (whirl, fisheye, ghost, color, brightness) use a fragment
  shader that mirrors `scratch-render`; a fixed-pipeline path and an exact pen
  fallback are available,
* monitors, the settings overlay, ask prompts, and list clipboard copy are drawn
  by the same renderer,
* the window is scaled from the logical stage size (detected from full-stage
  backdrop costumes, or `--stage-size`), and vsync is disabled so the runtime's
  own frame pacing controls the frame rate.

## Tests

* `make test` round-trips every `tests/*.json` / `tests/*.sb3` through
  `s2ir -> ir2s -> s2ir` and checks the IR matches (asset names may change).
* `make test-ir2cpp` generates, compiles, and runs every test project headless
  for two frames.
* `make benchmark` runs the arithmetic benchmark and checks the checksum.
* `bench/` contains the Scratch Benchmark project; see `bench/README.md`.
* `tools/vmrun.js` runs a project in the real Scratch VM for value comparison.

## Adding a block

1. Add one row to `common/blocks.h` (`H(...)`, `S(...)`, or `E(...)`) with the
   Scratch opcode, IR name, and slots in IR argument order.
2. If the block needs real logic (rather than a direct mapping), add a handler
   in `s2ir/sb3_to_ir.h`, `ir2s/ir_to_sb3.h`, and/or `ir2cpp/ir_to_cpp.h`.
3. Add a test project under `tests/` that uses it (a small `.json` or `.sb3`).
4. `make test test-ir2cpp`.

The IR and runtime are deliberately dependency-light: the tools are C++17, the
generated program is C++20 (coroutines), and the required external libraries are
nlohmann/json and zlib (plus SDL2/OpenGL for graphics and ImageMagick/librsvg
only at generation time).
