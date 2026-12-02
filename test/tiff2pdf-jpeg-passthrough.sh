#!/bin/sh
# tiff2pdf must pass JPEG-compressed strips through to a PDF whose JPEG
# stream is structurally valid and decodes to the pixels of the input,
# for single- and multi-strip images (merge request !811, issue #756).
. ${srcdir:-.}/common.sh
CHECKER=${CHECKER:-./test_tiff2pdf_jpeg}

# f_jpeg_pdf_roundtrip compress-options input name
f_jpeg_pdf_roundtrip ()
{
    v_options=$1
    v_input=$2
    v_name=$3
    v_tiff="o-tiff2pdf-jpeg-$v_name.tiff"
    v_pdf="o-tiff2pdf-jpeg-$v_name.pdf"
    v_wrapped="o-tiff2pdf-jpeg-$v_name-wrapped.tiff"
    f_test_convert "$TIFFCP $v_options" "$v_input" "$v_tiff"
    rm -f "$v_pdf"
    echo "$MEMCHECK $TIFF2PDF -o $v_pdf $v_tiff"
    $MEMCHECK "$TIFF2PDF" -o "$v_pdf" "$v_tiff" || exit 1
    echo "$MEMCHECK $CHECKER check $v_tiff $v_pdf $v_wrapped"
    $MEMCHECK "$CHECKER" check "$v_tiff" "$v_pdf" "$v_wrapped" || exit 1
}

# YCbCr single strip
f_jpeg_pdf_roundtrip "-c jpeg -r 256" "$IMG_RGB_3C_8B" ycbcr-single
# YCbCr with 16 rows per strip
f_jpeg_pdf_roundtrip "-c jpeg -r 16" "$IMG_RGB_3C_8B" ycbcr-multi
# RGB (no YCbCr conversion, with an injected APP14 marker), 16 rows/strip
f_jpeg_pdf_roundtrip "-c jpeg:r -r 16" "$IMG_RGB_3C_8B" rgb-multi
# Grayscale with 8 rows per strip
f_jpeg_pdf_roundtrip "-c jpeg -r 8" "$IMG_MINISBLACK_1C_8B" gray-multi

# A degenerate strip that ends inside the SOS marker segment with the
# bytes ff d9 must not crash tiff2pdf (it used to compute a negative
# remainder when trimming the EOI marker).
echo "$MEMCHECK $CHECKER gen-degenerate o-tiff2pdf-jpeg-degenerate.tiff"
$MEMCHECK "$CHECKER" gen-degenerate "o-tiff2pdf-jpeg-degenerate.tiff" \
    || exit 1
echo "$MEMCHECK $TIFF2PDF -o o-tiff2pdf-jpeg-degenerate.pdf" \
    "o-tiff2pdf-jpeg-degenerate.tiff"
$MEMCHECK "$TIFF2PDF" -o "o-tiff2pdf-jpeg-degenerate.pdf" \
    "o-tiff2pdf-jpeg-degenerate.tiff"
status=$?
if test $status -gt 1; then
    echo "tiff2pdf failed with status $status on a degenerate JPEG strip"
    exit 1
fi
exit 0
