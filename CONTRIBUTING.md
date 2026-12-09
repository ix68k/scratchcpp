# Contributing

Thanks for helping. The most useful contributions are small, focused fixes with a
test project that reproduces the original behaviour.

## Build and test

```bash
make
make test          # IR round trips
make test-ir2cpp   # generate -> compile -> run every test project
make benchmark     # arithmetic benchmark; checksum must match Scratch
```

If you change a block or the runtime, add a project under `tests/` that uses it.
A `.json` or `.sb3` file is picked up automatically by both test targets.
Generated programs are C++20 (coroutines); the tools themselves are C++17.

## Adding a Scratch block

1. Add one row to `common/blocks.h`:

   ```cpp
   S("motion_movesteps", "move", {N("STEPS")}),
   ```

   The table is used in both directions: `sb3 -> IR` reads the slot names, and
   `IR -> sb3` reads the slot types. Use `S` for statements, `E` for reporters,
   `H` for hats; the last `int` is the number of substacks (0, 1 for a C-block,
   2 for if/else).
2. If the block needs logic beyond a direct mapping, add a handler in
   `s2ir/sb3_to_ir.h`, `ir2s/ir_to_sb3.h`, and/or `ir2cpp/ir_to_cpp.h`.
3. Add a test project that uses the block.
4. Run `make test test-ir2cpp`.
5. If you renamed or added a block, regenerate the reference table in
   `docs/IR.md` with `python3 tools/gen_blocks_md.py`.

Some opcodes are special-cased and are not table rows: custom blocks
(`procedures_definition` / `procedures_call` / argument reporters),
`operator_mathop`, menu/dropdown shadows, `control_stop`, and extensions. See
the comments in `common/blocks.h` and `docs/IR.md`.

## Code layout

```
common/     IR model, text printer/parser, block table, zip reader, project bundle
s2ir/       Scratch JSON -> IR
ir2s/       IR -> Scratch JSON/.sb3
ir2cpp/     IR -> C++20; ir_to_cpp.h is the code generator,
            runtime_src.h is the embedded runtime
tests/      round-trip and generated-program tests
```

## Style

* C++17 for the tools, C++20 for generated code.
* Keep the dependency footprint small: nlohmann/json and zlib for the tools;
  SDL2/OpenGL are optional for graphics; ImageMagick/librsvg are only used at
  generation time.
* Prefer adding a table entry over a special case. If a special case is needed,
  explain why in a comment.
* Preserve Scratch semantics in optimisations. The fast-procedure paths
  (`fastSafe`, `plainSafe`, typed shadows, list caches) must flush/reload shared
  variables around calls; a wrong alias assumption shows up as subtly wrong
  project state, not a crash.
* Formatting: match the surrounding file (4 spaces in generated C++/IR, normal
  C++ style elsewhere). No automatic formatter is enforced.

## Benchmarks

Performance work is welcome, but please include the benchmark used and before /
after numbers. The Scratch Benchmark lives in `bench/`; see its README for the
reproduction steps and caveats. Avoid benchmark-only shortcuts unless they are
explicitly opt-in and documented.

## Reporting a bug

Include:

* the `.sb3` (or a minimal project that reproduces it),
* how it was converted (`s2ir`, `ir2cpp`),
* headless or graphics, compiler flags,
* expected vs actual behaviour, and any error output.

For rendering issues, a screenshot and the stage size help.

## License

By contributing you agree that your contribution is licensed under the project's
MIT license.
