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
 * the tag-list or directory printing code.  Malformed directory chains,
 * circular offsets and corrupted tag lists have historically caused
 * infinite loops and heap overflows in libtiff.
 *
 * This harness drives:
 *   - TIFFNumberOfDirectories() / TIFFSetDirectory()
 *   - TIFFGetTagListCount() / TIFFGetTagListEntry()
 *   - TIFFPrintDirectory()      (format string / print paths)
 *
 * The EXIF and GPS custom directories are deliberately not read here; they
 * are the subject of the dedicated tiff_read_exif_fuzzer.  Reading a custom
 * directory leaves the handle positioned on it, where a TIFFGetField() for
 * the next sub-IFD offset can match an anonymous field of a different type
 * and write through a va_arg that was never supplied.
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

    /* Sink for TIFFPrintDirectory(), opened once per input: this exercises
     * the format and print code paths.  A temporary file is used so that no
     * platform specific path such as /dev/null has to be hardcoded. */
    tiff_fuzz::FileHandle sink(std::tmpfile());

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
            static_cast<void>(TIFFGetTagListEntry(tif.get(), t));
        }

        if (sink)
        {
            TIFFPrintDirectory(tif.get(), sink.get(), 0);
        }
    }

    return 0;
}
