#!/bin/sh
# Chains both tools: project.json -> IR -> project -> IR, and checks the two IRs match.
# Usage: ./roundtrip.sh path/to/project.json
# Expects the tools in ./bin (run `make` first); override with S2IR= / IR2S=
# Exits non-zero if the round trip differs, so make/ctest can catch it.
set -e
S2IR=${S2IR:-./bin/s2ir}
IR2S=${IR2S:-./bin/ir2s}
in="$1"; tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

$S2IR "$in" "$tmp/a.ir" > /dev/null
$IR2S "$tmp/a.ir" "$tmp/out.json" > /dev/null
$S2IR "$tmp/out.json" "$tmp/b.ir" > /dev/null

# costume/sound file names change (placeholders get new hashes), so ignore those lists
strip() { awk '/^    (costumes|sounds):/ {print; skip=1; next} skip && /^        / {next} {skip=0; print}' "$1"; }
strip "$tmp/a.ir" > "$tmp/a2"
strip "$tmp/b.ir" > "$tmp/b2"

if diff -q "$tmp/a2" "$tmp/b2" > /dev/null; then
    echo "round trip OK"
else
    echo "round trip DIFFERS:"
    diff "$tmp/a2" "$tmp/b2" | head -20
    exit 1
fi

# For an .sb3 input, also check the project-folder route: s2ir writes the folder,
# ir2s rebuilds from it, and every costume/sound file must make it through.
case "$in" in
  *.sb3)
    if command -v unzip > /dev/null 2>&1; then
        $S2IR "$in" "$tmp/bundle" > /dev/null
        $IR2S "$tmp/bundle" "$tmp/b.sb3"
        unzip -Z1 "$in"       | grep -v '^project.json$' | sort > "$tmp/n1" || true
        unzip -Z1 "$tmp/b.sb3" | grep -v '^project.json$' | sort > "$tmp/n2" || true
        if diff -q "$tmp/n1" "$tmp/n2" > /dev/null; then
            echo "project folder OK"
        else
            echo "project folder lost or changed assets:"
            diff "$tmp/n1" "$tmp/n2"
            exit 1
        fi
    fi
    ;;
esac
