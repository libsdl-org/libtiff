/* Copyright (c) 2026 The libtiff contributors
 *
 * Permission to use, copy, modify, distribute, and sell this software
 * and its documentation for any purpose is hereby granted without fee,
 * provided that (i) the above copyright notices and this permission
 * notice appear in all copies of the software and its documentation,
 * and (ii) the names of the copyright holders may not be used in an
 * advertising or publicity relating to this software without specific
 * prior written permission.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION ANY
 * WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 */

/* Fuzz harness for the low-level TIFF read paths that no other harness
 * exercises:
 *
 *   - TIFFReadRawStrip()  : raw (still codec-compressed) strip bytes
 *   - TIFFReadRawTile()   : raw (still codec-compressed) tile bytes
 *   - TIFFReadScanline()  : row-by-row decode
 *
 * tiff_decode_fuzzer already covers the encoded strip/tile paths and
 * tiff_read_rgba_fuzzer the RGBA path, so this target deliberately does
 * not duplicate them.  The raw paths matter because TIFFReadRawStrip()
 * and TIFFReadRawTile() size their copy from the strip/tile byte-count
 * tags, and TIFFReadScanline() drives every codec through the row loop
 * instead of the strip loop.
 *
 * All work is bounded so that a single small input cannot run long:
 *   - at most kMaxStriles strip/tile reads per input
 *   - at most kMaxScanRows scanline reads per input
 *   - each raw buffer is sized from TIFFGetStrileByteCount() and reads
 *     whose reported size exceeds TIFF_FUZZ_MAX_ALLOC are skipped
 *   - every loop stops at the first error
 */

#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <memory>

#include <tiffio.h>

#include "tiff_handle.h"
#include "tiff_memory_reader.h"

static constexpr uint32_t kMaxStriles = 4096;
static constexpr uint32_t kMaxScanRows = 1024;

static void DummyHandler(const char *, const char *, va_list) {}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    TIFFSetErrorHandler(DummyHandler);
    TIFFSetWarningHandler(DummyHandler);

    TIFFMemoryReader reader{};
    tiff_fuzz::TiffHandle tif(TIFFOpenMemory("FuzzTIFF", data, size, &reader));
    if (!tif)
    {
        return 0;
    }

    if (TIFFIsTiled(tif.get()))
    {
        const auto ntiles = TIFFNumberOfTiles(tif.get());
        for (uint32_t t = 0; t < ntiles && t < kMaxStriles; ++t)
        {
            const auto nbytes = TIFFGetStrileByteCount(tif.get(), t);
            if (nbytes == 0 || nbytes > TIFF_FUZZ_MAX_ALLOC)
            {
                continue;
            }
            const auto buf =
                std::make_unique<uint8_t[]>(static_cast<size_t>(nbytes));
            if (TIFFReadRawTile(tif.get(), t, buf.get(),
                                static_cast<tmsize_t>(nbytes)) == -1)
            {
                break;
            }
        }
    }
    else
    {
        const auto nstrips = TIFFNumberOfStrips(tif.get());
        for (uint32_t s = 0; s < nstrips && s < kMaxStriles; ++s)
        {
            const auto nbytes = TIFFGetStrileByteCount(tif.get(), s);
            if (nbytes == 0 || nbytes > TIFF_FUZZ_MAX_ALLOC)
            {
                continue;
            }
            const auto buf =
                std::make_unique<uint8_t[]>(static_cast<size_t>(nbytes));
            if (TIFFReadRawStrip(tif.get(), s, buf.get(),
                                 static_cast<tmsize_t>(nbytes)) == -1)
            {
                break;
            }
        }
    }

    const auto scanlineSize = TIFFScanlineSize(tif.get());
    if (scanlineSize > 0 &&
        static_cast<size_t>(scanlineSize) <= TIFF_FUZZ_MAX_ALLOC)
    {
        uint32_t rows = 0;
        TIFFGetField(tif.get(), TIFFTAG_IMAGELENGTH, &rows);
        if (rows > kMaxScanRows)
        {
            rows = kMaxScanRows;
        }
        const auto buf =
            std::make_unique<uint8_t[]>(static_cast<size_t>(scanlineSize));
        for (uint32_t row = 0; row < rows; ++row)
        {
            if (TIFFReadScanline(tif.get(), buf.get(), row, 0) == -1)
            {
                break;
            }
        }
    }

    return 0;
}
