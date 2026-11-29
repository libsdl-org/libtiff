#!/bin/sh
#
# Check that every symbol exported through the libtiff linker map has a
# signature pin in test_api_signatures.cpp.
#
# Usage: check_api_pins.sh <map-file> <pin-file>
#
# The map lists one symbol per line ("    TIFFOpen;").  A symbol counts as
# pinned when the pin file binds its address ("= &TIFFOpen;", possibly
# wrapped onto a following line) on a line that is not commented out with
# "//".  Exits 1, listing the symbols, if any are missing.

if [ $# -ne 2 ]; then
    echo "usage: $0 <map-file> <pin-file>" >&2
    exit 2
fi

map=$1
pins=$2

for f in "$map" "$pins"; do
    if [ ! -r "$f" ]; then
        echo "$0: cannot read $f" >&2
        exit 2
    fi
done

symbols=$(sed -n 's/^[[:space:]]*\([A-Za-z_][A-Za-z0-9_]*\);[[:space:]]*$/\1/p' "$map")
if [ -z "$symbols" ]; then
    echo "$0: no symbols found in $map" >&2
    exit 2
fi

# The pin source without whole-line // comments.
code=$(grep -v '^[[:space:]]*//' "$pins")

total=0
missing=""
for sym in $symbols; do
    total=$((total + 1))
    if ! printf '%s\n' "$code" | grep -Eq "(^|[^A-Za-z0-9_])&${sym};"; then
        missing="$missing $sym"
    fi
done

if [ -n "$missing" ]; then
    echo "Symbols in $map without a signature pin in $pins:" >&2
    for sym in $missing; do
        echo "    $sym" >&2
    done
    exit 1
fi

echo "All $total symbols in $map have signature pins."
exit 0
