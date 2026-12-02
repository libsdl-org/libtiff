#!/bin/bash -eu
# Copyright (c) 1988-1997 Sam Leffler
# Copyright (c) 1991-1997 Silicon Graphics, Inc.
#
# Permission to use, copy, modify, distribute, and sell this software and
# its documentation for any purpose is hereby granted without fee, provided
# that (i) the above copyright notices and this permission notice appear in
# all copies of the software and related documentation, and (ii) the names of
# Sam Leffler and Silicon Graphics may not be used in any advertising or
# publicity relating to the software without the specific, prior written
# permission of Sam Leffler and Silicon Graphics.
#
# THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
# EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
# WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
#
# IN NO EVENT SHALL SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR
# ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
# OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
# WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
# LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
# OF THIS SOFTWARE.

# build zlib
pushd "$SRC/zlib"
./configure --static --prefix="$WORK"
make -j$(nproc) CFLAGS="$CFLAGS -fPIC"
make install
popd

# Build libjpeg-turbo
pushd "$SRC/libjpeg-turbo"
cmake . -DCMAKE_INSTALL_PREFIX=$WORK -DENABLE_STATIC=on -DENABLE_SHARED=off
make -j$(nproc)
make install
popd

# Build libjbig
pushd "$SRC/jbigkit"
if [ "$ARCHITECTURE" = "i386" ]; then
    echo "#!/bin/bash" > gcc
    echo "clang -m32 \$*" >> gcc
    chmod +x gcc
    PATH=$PWD:$PATH make lib
else
    make lib
fi

mv "$SRC"/jbigkit/libjbig/*.a "$WORK/lib/"
mv "$SRC"/jbigkit/libjbig/*.h "$WORK/include/"
popd

if [ "$ARCHITECTURE" != "i386" ]; then
    apt-get install -y liblzma-dev
fi

# Build libdeflate, if the project Dockerfile fetched it
extra_libs=""
if [ -d "$SRC/libdeflate" ]; then
    pushd "$SRC/libdeflate"
    cmake . -DCMAKE_INSTALL_PREFIX=$WORK -DLIBDEFLATE_BUILD_SHARED_LIB=OFF \
        -DLIBDEFLATE_BUILD_GZIP=OFF
    make -j$(nproc)
    make install
    popd
    extra_libs="$WORK/lib/libdeflate.a"
fi

cmake . -DCMAKE_INSTALL_PREFIX=$WORK -DBUILD_SHARED_LIBS=off
make -j$(nproc)
make install

for fuzzer in $(ls $SRC/libtiff/contrib/oss-fuzz/*fuzzer.cc); do
    name=$(basename $fuzzer | cut -f1 -d'.')
    # The fuzzers include libFuzzer's FuzzedDataProvider.h which needs
    # -std=c++17 or higher.
    if [ "$ARCHITECTURE" = "i386" ]; then
        $CXX $CXXFLAGS -std=c++17 -I$WORK/include \
            $SRC/libtiff/contrib/oss-fuzz/$name.cc -o $OUT/$name \
            $LIB_FUZZING_ENGINE $WORK/lib/libtiffxx.a $WORK/lib/libtiff.a $extra_libs $WORK/lib/libz.a $WORK/lib/libjpeg.a \
            $WORK/lib/libjbig.a $WORK/lib/libjbig85.a
    else
        $CXX $CXXFLAGS -std=c++17 -I$WORK/include \
            $SRC/libtiff/contrib/oss-fuzz/$name.cc -o $OUT/$name \
            $LIB_FUZZING_ENGINE $WORK/lib/libtiffxx.a $WORK/lib/libtiff.a $extra_libs $WORK/lib/libz.a $WORK/lib/libjpeg.a \
            $WORK/lib/libjbig.a $WORK/lib/libjbig85.a -Wl,-Bstatic -llzma -Wl,-Bdynamic
    fi
done

mkdir afl_testcases
(cd afl_testcases; tar xf "$SRC/afl_testcases.tgz")
mkdir tif
find afl_testcases -type f -name '*.tif' -exec mv -n {} tif/ \;
zip -rj tif.zip tif/
zip -j tif.zip \
    "$SRC/libtiff/test/images/lzw-single-strip.tiff" \
    "$SRC/libtiff/test/images/quad-lzw-compat.tiff" \
    "$SRC/libtiff/test/images/quad-tile.jpg.tiff" \
    "$SRC/libtiff/test/images/ojpeg_zackthecat_subsamp22_single_strip.tiff" \
    "$SRC/libtiff/test/images/ojpeg_chewey_subsamp21_multi_strip.tiff" \
    "$SRC/libtiff/test/images/ojpeg_single_strip_no_rowsperstrip.tiff" \
    "$SRC/libtiff/test/images/testfax3_bug54_1dnoEOL.tif" \
    "$SRC/libtiff/test/images/testfax3_bug_513.tiff" \
    "$SRC/libtiff/test/images/testfax4.tiff" \
    "$SRC/libtiff/test/images/logluv-3c-16b.tiff" \
    "$SRC/libtiff/test/images/test_float64_predictor2_le_lzw.tif" \
    "$SRC/libtiff/test/images/test_float64_predictor2_be_lzw.tif" \
    "$SRC/libtiff/test/images/test_two_ifds.tif" \
    "$SRC/libtiff/test/images/custom_dir_EXIF_GPS.tiff" \
    "$SRC/libtiff/test/images/tiff_with_subifd_chain.tif" \
    "$SRC/libtiff/test/images/test_ifd_loop_subifd.tif"

# Every harness that takes whole-TIFF input shares the seed corpus and
# dictionary.  (write_fuzzer and tiff_packbits_fuzzer take raw non-TIFF
# data, so they are deliberately not seeded from it.)
for name in tiff_read_rgba_fuzzer tiff_decode_fuzzer tiff_read_strips_fuzzer \
    tiff_custom_io_fuzzer tiff_directory_fuzzer tiff_read_exif_fuzzer; do
    cp tif.zip "$OUT/${name}_seed_corpus.zip"
    cp "$SRC/libtiff/contrib/oss-fuzz/tiff.dict" "$OUT/$name.dict"
done
