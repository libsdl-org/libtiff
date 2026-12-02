#!/bin/sh
# tiffcrop must copy a tiled bilevel image unchanged, whatever the heap holds.
. ${srcdir:-.}/common.sh
# f_test_convert sets the variables infile and outfile, so use other names.
original="$srcdir/images/miniswhite-1c-1b.tiff"
tiled="o-tiffcrop-tiled-bilevel-in.tiff"
cropped="o-tiffcrop-tiled-bilevel-out.tiff"
f_test_convert "$TIFFCP -c none -t -w 16 -l 16" "$original" "$tiled"
# glibc fills new heap blocks with a nonzero byte, as AddressSanitizer does.
MALLOC_PERTURB_=170
export MALLOC_PERTURB_
f_test_convert "$TIFFCROP -c none -s" "$tiled" "$cropped"
$MEMCHECK "$TIFFCMP" -t "$original" "$cropped"
