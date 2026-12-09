#!/usr/bin/env python3
"""Print the IR block reference (Markdown) from common/blocks.h.

    python3 tools/gen_blocks_md.py > /tmp/blocks.md

The output is what is appended under "Block reference" in docs/IR.md.  The table
in common/blocks.h is the single source of truth, so regenerate the docs table
after adding or renaming a block.
"""
import re
from collections import OrderedDict
from pathlib import Path


def main() -> None:
    src = Path(__file__).resolve().parent.parent / "common" / "blocks.h"
    text = src.read_text()
    body = text[text.index("inline const std::vector<BlockDef>& all()"):]
    body = body[:body.index("\n    };")]

    # Associate each entry with the nearest preceding `// ---- section ----`.
    sections = {}
    current = "(misc)"
    for line_no, line in enumerate(body.split("\n")):
        m = re.match(r"\s*// ---- (.*?)(?: -+)?$", line)
        if m:
            current = m.group(1).strip()
        sections[line_no] = current

    slot_names = {
        "N": "number", "PN": "positive number", "WN": "whole number",
        "I": "integer", "ANG": "angle", "COL": "colour", "T": "text",
        "B": "boolean", "BC": "broadcast", "F": "dropdown", "V": "variable",
        "L": "list", "BF": "broadcast", "M": "menu",
    }
    groups = OrderedDict()
    for m in re.finditer(r"\b([HSE])\(", body):
        kind = m.group(1)
        start = m.start() + 1
        depth = 0
        i = start
        while i < len(body):
            if body[i] == "(":
                depth += 1
            elif body[i] == ")":
                depth -= 1
                if depth == 0:
                    i += 1
                    break
            i += 1
        entry = body[start:i]
        strings = re.findall(r'"([^"]*)"', entry)
        if len(strings) < 2:
            continue
        opcode, ir_name = strings[0], strings[1]
        rest = entry[entry.find('"', entry.find('"') + 1) + 1:]
        slots = [(s.group(1), s.group(2)) for s in
                 re.finditer(r'\b(N|PN|WN|I|ANG|COL|T|B|BC|F|V|L|BF|M)\("([^"]+)"', rest)]
        sub = re.search(r",\s*(\d+)\)\s*$", entry)
        line_no = body[:m.start()].count("\n")
        groups.setdefault(sections.get(line_no, "(misc)"), []).append(
            (kind, ir_name, opcode, slots, sub.group(1) if sub else "0"))

    for section, entries in groups.items():
        print(f"### {section}\n")
        print("| IR | Kind | Arguments |")
        print("|---|---|---|")
        for kind, ir_name, opcode, slots, substacks in entries:
            args = ", ".join(f"`{name}` {slot_names.get(t, t)}" for t, name in slots) or "—"
            if substacks == "1":
                args += " · C-block body"
            elif substacks == "2":
                args += " · if/else bodies"
            kind_name = "hat" if kind == "H" else "reporter" if kind == "E" else "statement"
            print(f"| `{ir_name}` | {kind_name} | {args} |")
        print()


if __name__ == "__main__":
    main()
