/* Copyright (c) 2026 The libtiff contributors
 *
 * Permission to use, copy, modify, distribute, and sell this software
 * and its documentation for any purpose is hereby granted without fee,
 * provided that the above copyright notices and this permission
 * notice appear in all copies of the software and its documentation,
 * and (ii) the names of the copyright holders may not be used in an
 * advertising or publicity relating to the software without specific
 * prior written permission.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION ANY
 * WARRANTY OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NONINFRINGEMENT. IN NO EVENT SHALL THE COPYRIGHT HOLDERS BE LIABLE
 * FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF
 * CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
 * WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Fuzz harness for the libtiff IFD / directory-traversal paths.
 *
 * The existing tiff_decode_fuzzer and tiff_read_rgba_fuzzer harnesses open
 * a single image; neither walks a multi-directory TIFF, and neither reaches
 * the EXIF/GPS sub-IFD readers or the directory printing code.  Malformed
 * directory chains, circular offsets and corrupted EXIF blocks have
 * historically caused infinite loops and heap overflows in libtiff.
 *
 * This harness drives:
 *   - TIFFNumberOfDirectories() / TIFFSetDirectory()
 *   - TIFFGetTagListCount() / TIFFGetTagListEntry()
 *   - TIFFPrintDirectory()      (format string / print paths)
 *   - TIFFReadEXIFDirectory()   (EXIF sub-IFD)
 *   - TIFFReadGPSDirectory()    (GPS sub-IFD)
 *
 * Every loop is bounded so a single small input cannot run long.
 */

#include <cstdarg>
#include <cstddef>
#include <cstdint>

#include <tiffio.h>

#include "tiff_handle.h"
#include "tiff_memory_reader.h"

static constexpr uint32_t kMaxDirectories = 1024;
static constexpr int kMaxTags = 4096;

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

    /* Walk every IFD in the file. */
    tdir_t ndirs = TIFFNumberOfDirectories(tif.get());
    if (ndirs > kMaxDirectories)
    {
        ndirs = kMaxDirectories; /* cap against adversarial inputs */
    }

    for (tdir_t d = 0; d < ndirs; ++d)
    {
        if (!TIFFSetDirectory(tif.get(), d))
        {
            break;
        }

        /* Iterate all tags in this directory. */
        int tagcount = TIFFGetTagListCount(tif.get());
        if (tagcount > kMaxTags)
        {
            tagcount = kMaxTags;
        }
        for (int t = 0; t < tagcount; ++t)
        {
            (void)TIFFGetTagListEntry(tif.get(), t);
        }

        /* Try printing the directory: this exercises the format and print
         * code paths.  A temporary file is used as a sink so that no
         * platform specific path such as /dev/null has to be hardcoded. */
        tiff_fuzz::FileHandle sink(std::tmpfile());
        if (sink)
        {
            TIFFPrintDirectory(tif.get(), sink.get(), 0);
        }

        /* Try the EXIF sub-IFD. */
        uint64_t exif_offset = 0;
        if (TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exif_offset) &&
            exif_offset != 0)
        {
            (void)TIFFReadEXIFDirectory(tif.get(),
                                        static_cast<toff_t>(exif_offset));
        }

        /* Try the GPS sub-IFD. */
        uint64_t gps_offset = 0;
        if (TIFFGetField(tif.get(), TIFFTAG_GPSIFD, &gps_offset) &&
            gps_offset != 0)
        {
            (void)TIFFReadGPSDirectory(tif.get(),
                                       static_cast<toff_t>(gps_offset));
        }
    }

    return 0;
}
