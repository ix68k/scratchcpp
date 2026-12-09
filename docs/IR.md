# The scratchcpp IR

The IR (intermediate representation) is a plain-text form of a Scratch 3 project.
It is designed to be readable, diffable, and editable by hand. The three tools all
speak it:

```
project.sb3 / project.json  --(s2ir)-->  IR  --(ir2s)-->  project.sb3
                                     |
                                     +--(ir2cpp)-->  standalone C++20 program
```

The parser (`common/ir_parse.h`) and printer (`common/ir.h`) are shared, so an IR
file written by `s2ir` can be converted back by `ir2s` and re-parsed by `ir2cpp`.
`make test` round-trips every project in `tests/` to check this property
(asset file names are allowed to change because placeholders get new hashes).

This document describes the syntax. The block reference at the end is generated
from `common/blocks.h`, which is the single source of truth for the Scratch
opcode ↔ IR name mapping.

---

## 1. Lexical rules

* **Indentation:** four spaces per level. **Tabs are rejected.**
* Blank lines and lines whose first non-space character is `#` are ignored.
  Comments are line-based; there are no trailing comments.
* Target headers and properties are indented 0 and 4 spaces respectively.
  Statements under `code:` start at 8 spaces and nest by four more.
* A target header is a name followed by `:`. `global:` is the stage; every other
  header is a sprite. Target names may contain spaces.
* Property lines are `key: value`, **one property per line** (the parser reads
  everything after the first `:` as the value).
* Strings use double quotes. `\n` is a newline; a backslash before any other
  character emits that character (so `\"` is a quote and `\\` is a backslash).
* Numbers are written bare (`10`, `-3.5`, `1e3`). A number that must stay text is
  quoted (`"10"`, `"007"`). This distinction is preserved.
* Bare names (`score`, `my_var`) parse as identifiers. Whether an identifier is a
  variable, a list, a custom block, or a reporter is resolved later from scope.

## 2. File structure

```text
global:                       # the stage (exactly one)
    variables:
    lists:
    costumes:
        costume("backdrop", "backdrop.svg", 480, 360, 1)
    costume: 0
    layer: 0
    code:
        whenFlag
        broadcast("start")

My Sprite:
    volume: 100
    x: 0
    y: 0
    dir: 90
    size: 100
    visible: true
    sounds:
        sound("Pop", "pop.wav", 48000, 9600)
    variables:
        score
        var(my_var, "007", "my var")
    lists:
        list(high_scores, "high scores", 1, "two", 3.5)
    monitors:
        monitor(score, "default", 5, 5, true, 0, 100, true)
        listmonitor(high_scores, "list", 5, 40, true)
    costumes:
        costume("walk 1", "walk1.png", 47.25, 30.125, 2)
    costume: 0
    layer: 1
    draggable: false
    rottype: 3
    code:
        whenFlag
        setVar(score, 0)
        ...
```

### Target properties

| Property | Meaning |
|---|---|
| `volume` | sprite volume, 0–100 |
| `x`, `y` | initial position (sprites only) |
| `dir` | initial direction, 90 = right |
| `size` | initial size, 100 = 100 % |
| `visible` | `true` / `false` |
| `sounds` | child block of `sound(...)` declarations |
| `variables` | child block of variable declarations |
| `lists` (`list:` is accepted) | child block of list declarations |
| `monitors` | child block of `monitor(...)` / `listmonitor(...)` |
| `costumes` | child block of `costume(...)` declarations |
| `costume` | current costume index (0-based) |
| `layer` | layer order |
| `draggable` | `true` / `false` |
| `rottype` | 1 = don't rotate, 2 = left-right, 3 = all around |
| `code` | scripts; statements indented 8 spaces |

Properties and declarations may be omitted; defaults are used. The stage omits
sprite-only properties. A minimal hand-written project only needs a target
header, `costumes:` (a costume is useful for size/rotation), and `code:`.

### Variables

```text
variables:
    score                                  # bare name, starts at 0
    var(my_var, "007", "my var")           # name, starting value, displayed name
    "my variable"                          # quoted name, starts at 0
```

* The first argument of `var(...)` is the **IR identifier** (safe, usually
  `[A-Za-z0-9_]+`). `s2ir` sanitizes the Scratch name for this identifier and
  keeps the Scratch-visible name in the third argument.
* A bare name is equivalent to `var(name, 0, name)`.
* Starting values are numbers or quoted text; the distinction is preserved
  (`"007"` stays text).
* Other sprites read a variable by its displayed name as well; this is why the
  third argument exists.

### Lists

```text
lists:
    high_scores                            # empty list
    list(scores, "scores", 1, 2, 3)        # name, displayed name, items...
    "scores"                               # quoted name, empty
```

Items are numbers or quoted text. Lists are 1-based in Scratch; the IR stores
items in order, so the first item is index 1 in expressions.

### Costumes

```text
costumes:
    "cat.svg"                                            # minimal form
    costume("walk 1", "walk1.png", 47.25, 30.125, 2)     # name, file, cx, cy, resolution
```

`cx`/`cy` are the rotation centre in costume pixels. `resolution` is Scratch's
bitmap resolution (1 for normal, 2 for 2× assets). When `cx`, `cy` is omitted,
the centre comes from the image file. `costume: N` selects the initial costume
(0-based index).

Asset files are looked up in the project folder's `assets/` directory (or next
to a bare `.ir` file). `ir2s` generates placeholders for missing files.

### Sounds

```text
sounds:
    "pop.wav"                                   # metadata read from the file
    sound("Pop", "pop.wav", 48000, 9600)        # name, file, sample rate, sample count
```

### Monitors

```text
monitors:
    monitor(score, "default", 5, 5, true, 0, 100, true)
    monitor(score, "slider", 5, 5, true, 0, 100, false, 120, 24)
    listmonitor(high_scores, "list", 5, 40, true)
    listmonitor(high_scores, "list", 5, 40, true, 200, 160)
```

* `monitor(name, mode, x, y, visible, min, max, discrete[, width, height])`
* `listmonitor(name, mode, x, y, visible[, width, height])`
* `name` is the IR identifier of the variable/list, not the displayed name.
* Modes: `default`, `large`, `slider`, `list`. `min`/`max`/`discrete` apply to
  slider monitors. Width/height `0` means "choose from the content".

## 3. Expressions

Expressions appear as arguments to statements and reporters.

| Form | Example | Meaning |
|---|---|---|
| number | `10`, `-3.5`, `1e3` | numeric literal |
| text | `"hello"`, `"007"` | text literal |
| identifier | `score`, `my_list` | variable/list, or a nullary reporter (`timer`) |
| call | `add(1, 2)` | reporter call, arguments in IR order |
| argument | `$n`, `$"is compiled?"` | custom-block argument |
| list content | `scores` | in Scratch this is the `list contents` reporter when a list is used in an expression |

Boolean reporters (`gt`, `lt`, `eq`, `and`, `or`, `not`, `contains`, ...) are
ordinary expressions. They are only valid where a boolean is expected (for
example the condition of `if`, `ifElse`, `repeatUntil`, `while`, `waitUntil`).

Some reporters have no arguments (`timer`, `xPos`, `mouseDown`, `daysSince2000`,
`answer`, `username`, ...). They can be written as bare identifiers in hand-written
IR; the parser resolves them after variables and lists.

Arithmetic follows Scratch's JavaScript-style number conversion: `add`, `sub`,
`mul`, `div`, `mod`, `round`, and the `mathop` functions (`abs`, `floor`, `ceil`,
`sqrt`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `ln`, `log`, `exp`, `pow10`).

## 4. Statements and scripts

A script starts with a **hat** at 8 spaces. Statements follow at the same depth.
Blocks with a body end in `:`; their body is indented four spaces. `ifElse` may
have two bodies separated by `else:` at the parent depth.

```text
code:
    whenFlag
    setVar(score, 0)
    forever
        changeX(1)
        ifElse(gt(xPos(), 200))
            setX(-200)
        else:
            wait(0.01)
```

Available hats are listed in the block reference (`whenFlag`, `whenKey`,
`whenBroadcast`, `whenClone`, `whenGreater`, `whenTouching`, ...). See
`common/blocks.h` for the exact argument names.

### Common statements

* `setVar(name, value)`, `addVar(name, delta)`
* `listAdd(list, item)`, `listInsert(list, index, item)`,
  `listReplace(list, index, item)`, `listDelete(list, index)`,
  `listClear(list)`
* `broadcast(name)`, `broadcastWait(name)`
* `wait(seconds)`, `waitUntil(condition)`
* `repeat(n)`, `repeatUntil(condition)`, `while(condition)`, `forever`
* `if(condition)`, `ifElse(condition)`
* `stop("all")`, `stop("this script")`, `stop("other scripts in sprite")`
* `createClone("_myself_")`, `createClone("SpriteName")`, `deleteClone`
* Motion, looks, sound, sensing, and pen blocks as in the table.

### Procedures (custom blocks)

A definition is a script with a `define` or `defineWarp` hat. The first argument
is the block's **procedure code** (its text with `%s`/`%b` argument slots), and
the remaining arguments are `$name` argument declarations.

```text
define(my_block__s, $n)          # the block "my block %s"
    setVar(result, add($n, 1))

defineWarp(Do - thing %s, $"final x")   # exact spelling when the short form is ambiguous
    ...
```

* `define` is a normal custom block. `defineWarp` is "run without screen refresh"
  (warp mode).
* `%s` is a string/number slot and `%b` is a boolean slot. The number of `%s`/`%b`
  slots must equal the number of `$` arguments.
* A call is written `call(my_block__s, 1)` or `call("Do - thing %s", 1)`.
  Calls are always a statement; Scratch custom blocks do not return values.
* The bare-name form (`my_block__s`) is a reversible encoding: `__s`/`__b` mark
  slots, other underscores are spaces. If the encoding would not reproduce the
  exact block text, `s2ir` writes the quoted text instead.

### Special identifiers

* `_myself_` in `createClone` refers to the current sprite.
* A custom-block argument named `is compiled?` or `is TurboWarp?` is kept as
  `$"is compiled?"` / `$"is TurboWarp?"`. These are occasionally used outside a
  definition as a fork-specific boolean; scratchcpp treats them according to the
  runtime.
* Broadcast names, costume names, backdrop names, and sound names are strings,
  not identifiers.

## 5. What the IR preserves

* All blocks in `common/blocks.h`, including the pen extension.
* Variable/list starting values and the number-vs-text distinction.
* Costume centre points, bitmap resolution, sounds' rate/sample count.
* Monitor positions, modes, ranges, visibility, and sizes.
* Script order (editor order: top-to-bottom, then left-to-right).
* Custom-block text and argument names.

What it does **not** keep: editor comments, the visual position of scripts,
cloud-variable flags, and stage tempo/video/text-to-speech settings. A custom
block's stored default argument values are rewritten to match its argument count.
`ir2s` stacks scripts in one column.

## 6. Hand-writing IR

A minimal project can be very small:

```text
global:
    costumes:
        "backdrop.svg"
    code:
        whenFlag
        setVar(score, 0)

Sprite1:
    costumes:
        "cat.svg"
    code:
        whenFlag
        forever
            changeX(1)
            ifElse(gt(xPos(), 200))
                setX(-200)

```

Things to remember:

* Exactly one `global:` target.
* Every script starts with a hat; hats do not take `:`.
* Bodies are indented four more spaces than their parent.
* A missing `costumes:` block is allowed, but the sprite will have no visible
  costume and some blocks (costume reporters, touching) will behave differently.
* `s2ir` is the easiest way to discover the exact spelling of a block: convert a
  project that uses it and read the IR.
* `ir2cpp` reports an error with a line number for unknown statements/reporters;
  `ir2s` reports missing assets and writes placeholders.

## 7. Error reporting and debugging

* `s2ir`/`ir2s`/`ir2cpp` print `error: line N: ...` (or the offending block name)
  and exit non-zero.
* `make test` round-trips `tests/*.json` and `tests/*.sb3`.
* `make test-ir2cpp` turns every test project into a C++ program, compiles it,
  and runs it for two frames headless.
* `tools/vmrun.js` (requires `npm install scratch-vm`) runs a project in the
  real Scratch VM for comparison.

## 8. Block reference

The table below is generated from `common/blocks.h`, the authoritative table used
by `s2ir` and `ir2s` (`python3 tools/gen_blocks_md.py` prints it). "Kind" is hat /
statement / reporter. "Arguments" lists the Scratch slot names in IR argument
order; `· C-block body` and `· if/else bodies` mean the statement has nested
bodies.

Special-cased blocks that are not rows in the table:

* custom blocks — `define` / `defineWarp` / `call` (section 4)
* `operator_mathop` — dropdown maps to `abs`, `floor`, `ceil`, `sqrt`, `sin`,
  `cos`, `tan`, `asin`, `acos`, `atan`, `ln`, `log`, `exp`, `pow10`
* `argument_reporter_string_number` / `argument_reporter_boolean` — `$name`
* variable/list/costume/backdrop/sound dropdown shadows — plain names/strings
* `control_stop` — `stop("all" | "this script" | "other scripts in sprite")`
* `sensing_of` — `attrOf(property, object)`
* extensions other than pen are not in the table. `s2ir` fails on an unsupported
  opcode rather than silently dropping it (unknown top-level opcodes produce a
  warning and are skipped).

### hats

| IR | Kind | Arguments |
|---|---|---|
| `whenFlag` | hat | — |
| `whenClicked` | hat | — |
| `whenClicked` | hat | — |
| `whenClone` | hat | — |
| `whenKey` | hat | `KEY_OPTION` dropdown |
| `whenBackdrop` | hat | `BACKDROP` dropdown |
| `whenBroadcast` | hat | `BROADCAST_OPTION` broadcast |
| `whenGreater` | hat | `WHENGREATERTHANMENU` dropdown, `VALUE` number |
| `whenTouching` | hat | `TOUCHINGOBJECTMENU` menu |

### motion

| IR | Kind | Arguments |
|---|---|---|
| `move` | statement | `STEPS` number |
| `turnRight` | statement | `DEGREES` number |
| `turnLeft` | statement | `DEGREES` number |
| `goTo` | statement | `TO` menu |
| `goToXY` | statement | `X` number, `Y` number |
| `glideTo` | statement | `SECS` number, `TO` menu |
| `glideToXY` | statement | `SECS` number, `X` number, `Y` number |
| `pointDir` | statement | `DIRECTION` angle |
| `pointTowards` | statement | `TOWARDS` menu |
| `changeX` | statement | `DX` number |
| `setX` | statement | `X` number |
| `changeY` | statement | `DY` number |
| `setY` | statement | `Y` number |
| `bounce` | statement | — |
| `setRotStyle` | statement | `STYLE` dropdown |
| `xPos` | reporter | — |
| `yPos` | reporter | — |
| `direction` | reporter | — |

### looks

| IR | Kind | Arguments |
|---|---|---|
| `say` | statement | `MESSAGE` text |
| `sayFor` | statement | `MESSAGE` text, `SECS` number |
| `think` | statement | `MESSAGE` text |
| `thinkFor` | statement | `MESSAGE` text, `SECS` number |
| `show` | statement | — |
| `hide` | statement | — |
| `setCostume` | statement | `COSTUME` menu |
| `setBackdrop` | statement | `BACKDROP` menu |
| `setBackdropWait` | statement | `BACKDROP` menu |
| `nextCostume` | statement | — |
| `nextBackdrop` | statement | — |
| `changeEffect` | statement | `EFFECT` dropdown, `CHANGE` number |
| `setEffect` | statement | `EFFECT` dropdown, `VALUE` number |
| `clearEffects` | statement | — |
| `changeSize` | statement | `CHANGE` number |
| `setSize` | statement | `SIZE` number |
| `goToLayer` | statement | `FRONT_BACK` dropdown |
| `moveLayers` | statement | `FORWARD_BACKWARD` dropdown, `NUM` integer |
| `size` | reporter | — |
| `costume` | reporter | `NUMBER_NAME` dropdown |
| `backdrop` | reporter | `NUMBER_NAME` dropdown |

### sound

| IR | Kind | Arguments |
|---|---|---|
| `playSound` | statement | `SOUND_MENU` menu |
| `playSoundWait` | statement | `SOUND_MENU` menu |
| `stopSounds` | statement | — |
| `setSoundEffect` | statement | `EFFECT` dropdown, `VALUE` number |
| `changeSoundEffect` | statement | `EFFECT` dropdown, `VALUE` number |
| `clearSoundEffects` | statement | — |
| `setVolume` | statement | `VOLUME` number |
| `changeVolume` | statement | `VOLUME` number |
| `volume` | reporter | — |

### events

| IR | Kind | Arguments |
|---|---|---|
| `broadcast` | statement | `BROADCAST_INPUT` broadcast |
| `broadcastWait` | statement | `BROADCAST_INPUT` broadcast |

### control

| IR | Kind | Arguments |
|---|---|---|
| `wait` | statement | `DURATION` positive number |
| `repeat` | statement | `TIMES` whole number · C-block body |
| `forever` | statement | — · C-block body |
| `if` | statement | `CONDITION` boolean · C-block body |
| `ifElse` | statement | `CONDITION` boolean · if/else bodies |
| `waitUntil` | statement | `CONDITION` boolean |
| `repeatUntil` | statement | `CONDITION` boolean · C-block body |
| `while` | statement | `CONDITION` boolean · C-block body |
| `forEach` | statement | `VARIABLE` variable, `VALUE` whole number · C-block body |
| `stop` | statement | `STOP_OPTION` dropdown |
| `createClone` | statement | `CLONE_OPTION` menu |
| `deleteClone` | statement | — |

### sensing

| IR | Kind | Arguments |
|---|---|---|
| `ask` | statement | `QUESTION` text |
| `resetTimer` | statement | — |
| `setDragMode` | statement | `DRAG_MODE` dropdown |
| `touching` | reporter | `TOUCHINGOBJECTMENU` menu |
| `touchingColor` | reporter | `COLOR` colour |
| `colorTouching` | reporter | `COLOR` colour, `COLOR2` colour |
| `distanceTo` | reporter | `DISTANCETOMENU` menu |
| `timer` | reporter | — |
| `attrOf` | reporter | `PROPERTY` dropdown, `OBJECT` menu |
| `mouseX` | reporter | — |
| `mouseY` | reporter | — |
| `mouseDown` | reporter | — |
| `keyPressed` | reporter | `KEY_OPTION` menu |
| `current` | reporter | `CURRENTMENU` dropdown |
| `daysSince2000` | reporter | — |
| `loudness` | reporter | — |
| `answer` | reporter | — |
| `username` | reporter | — |
| `translate` | reporter | `WORDS` text, `LANGUAGE` menu |
| `viewerLanguage` | reporter | — |

### operators

| IR | Kind | Arguments |
|---|---|---|
| `add` | reporter | `NUM1` number, `NUM2` number |
| `sub` | reporter | `NUM1` number, `NUM2` number |
| `mul` | reporter | `NUM1` number, `NUM2` number |
| `div` | reporter | `NUM1` number, `NUM2` number |
| `mod` | reporter | `NUM1` number, `NUM2` number |
| `lt` | reporter | `OPERAND1` text, `OPERAND2` text |
| `eq` | reporter | `OPERAND1` text, `OPERAND2` text |
| `gt` | reporter | `OPERAND1` text, `OPERAND2` text |
| `and` | reporter | `OPERAND1` boolean, `OPERAND2` boolean |
| `or` | reporter | `OPERAND1` boolean, `OPERAND2` boolean |
| `not` | reporter | `OPERAND` boolean |
| `random` | reporter | `FROM` number, `TO` number |
| `join` | reporter | `STRING1` text, `STRING2` text |
| `letterOf` | reporter | `LETTER` whole number, `STRING` text |
| `length` | reporter | `STRING` text |
| `contains` | reporter | `STRING1` text, `STRING2` text |
| `round` | reporter | `NUM` number |

### variables & lists (variable/list first, to match `setVar(my_variable, 0)`)

| IR | Kind | Arguments |
|---|---|---|
| `setVar` | statement | `VARIABLE` variable, `VALUE` text |
| `addVar` | statement | `VARIABLE` variable, `VALUE` number |
| `showVar` | statement | `VARIABLE` variable |
| `hideVar` | statement | `VARIABLE` variable |
| `listAdd` | statement | `LIST` list, `ITEM` text |
| `listDelete` | statement | `LIST` list, `INDEX` integer |
| `listClear` | statement | `LIST` list |
| `listInsert` | statement | `LIST` list, `INDEX` integer, `ITEM` text |
| `listReplace` | statement | `LIST` list, `INDEX` integer, `ITEM` text |
| `showList` | statement | `LIST` list |
| `hideList` | statement | `LIST` list |
| `listItem` | reporter | `LIST` list, `INDEX` integer |
| `listIndexOf` | reporter | `LIST` list, `ITEM` text |
| `listLength` | reporter | `LIST` list |
| `listContains` | reporter | `LIST` list, `ITEM` text |

### pen (extension)

| IR | Kind | Arguments |
|---|---|---|
| `penClear` | statement | — |
| `penStamp` | statement | — |
| `penDown` | statement | — |
| `penUp` | statement | — |
| `penSetColor` | statement | `COLOR` colour |
| `penChangeParam` | statement | `COLOR_PARAM` menu, `VALUE` number |
| `penSetParam` | statement | `COLOR_PARAM` menu, `VALUE` number |
| `penChangeSize` | statement | `SIZE` number |
| `penSetSize` | statement | `SIZE` number |
| `penSetShade` | statement | `SHADE` number |
| `penChangeShade` | statement | `SHADE` number |
| `penSetHue` | statement | `HUE` number |
| `penChangeHue` | statement | `HUE` number |

