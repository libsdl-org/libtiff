/* Copyright (c) 1988-1997 Sam Leffler
 * Copyright (c) 1991-1997 Silicon Graphics, Inc.
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * Sam Leffler and Silicon Graphics may not be used in any advertising or
 * publicity relating to the software without the specific, prior written
 * permission of Sam Leffler and Silicon Graphics.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
 * WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 *
 * IN NO EVENT SHALL SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR
 * ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
 * OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
 * LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
 * OF THIS SOFTWARE.
 */

/*
 * Fuzz target for the EXIF and GPS private-IFD (custom directory) parser.
 *
 * The existing decode fuzzers walk the main IFD chain with TIFFReadDirectory()
 * and decode image data, but they never descend into the EXIF (tag 34665) or
 * GPS (tag 34853) private IFDs. Those are read through a separate, tag-driven
 * code path -- TIFFReadEXIFDirectory()/TIFFReadGPSDirectory() ->
 * TIFFReadCustomDirectory() in tif_dirread.c -- with its own directory-entry
 * loop and per-field value readers. The pointed-to offset comes straight from
 * the (attacker-controlled) EXIFIFD/GPSIFD tag value, so this harness exercises
 * that offset handling and the custom-directory field parsing on untrusted
 * input, a surface the current fuzzers do not reach.
 */

#include <cstdarg>
#include <cstdint>

#include <tiffio.h>

#include "tiff_handle.h"
#include "tiff_memory_reader.h"

/* Bound the number of main directories walked, mirroring tiff_decode_fuzzer.cc,
 * so a crafted deep/looping IFD chain cannot turn into a timeout. */
static const uint16_t MAX_DIRS = 16;

extern "C" void handle_error(const char *, const char *, va_list) {}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *Data, size_t Size)
{
#ifndef STANDALONE
    TIFFSetErrorHandler(handle_error);
    TIFFSetWarningHandler(handle_error);
#endif

    /* The memory reader keeps short reads from poisoning later seeks (a
     * failed std::istream read sets a persistent failbit, which would end
     * the walk at the first truncated EXIF directory), and it sets 64 MiB
     * single and cumulative allocation limits. */
    TIFFMemoryReader reader;
    tiff_fuzz::TiffHandle handle(
        TIFFOpenMemory("MemTIFF", Data, Size, &reader));
    if (!handle)
    {
        return 0;
    }
    TIFF *tif = handle.get();

    for (uint16_t dirIndex = 0; dirIndex < MAX_DIRS; dirIndex++)
    {
        /* TIFFSetDirectory() re-reads the main directory from scratch, which
         * both advances the walk and restores a clean parser state after a
         * previous custom-directory read (TIFFReadEXIFDirectory() leaves the
         * TIFF positioned on the EXIF directory). It returns 0 once dirIndex is
         * past the end of the chain. */
        if (!TIFFSetDirectory(tif, dirIndex))
        {
            break;
        }

        toff_t exifOffset = 0;
        if (TIFFGetField(tif, TIFFTAG_EXIFIFD, &exifOffset))
        {
            TIFFReadEXIFDirectory(tif, exifOffset);
            /* Reading the custom directory clobbered the main-directory state;
             * restore it before reading the GPS IFD (or moving on). */
            if (!TIFFSetDirectory(tif, dirIndex))
            {
                break;
            }
        }

        toff_t gpsOffset = 0;
        if (TIFFGetField(tif, TIFFTAG_GPSIFD, &gpsOffset))
        {
            TIFFReadGPSDirectory(tif, gpsOffset);
        }
    }

    return 0;
}
