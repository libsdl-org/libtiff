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

/* Fuzz harness for TIFFReadRGBAImageOriented() and TIFFRGBAImageGet().
 *
 * The existing tiff_read_rgba_fuzzer calls TIFFReadRGBAImage() with
 * orientation 0 only.  TIFFReadRGBAImageOriented() adds an explicit
 * orientation parameter (1..8, matching the EXIF orientations) that routes
 * through different pixel-transform paths (flip/rotate/transpose).
 * Additionally, TIFFRGBAImageGet() is the lower-level interface that
 * TIFFReadRGBAImage* calls internally; exercising it directly reaches
 * additional code paths.
 *
 * This harness drives:
 *   - TIFFReadRGBAImageOriented() for all eight EXIF orientations
 *   - TIFFRGBAImageBegin() + TIFFRGBAImageGet() (low-level path)
 *
 * The raster is bounded so that a single small input cannot exhaust memory.
 */

#include <array>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <tiffio.h>

#include "tiff_handle.h"
#include "tiff_memory_reader.h"

static constexpr uint64_t kMaxPixels = 64ULL * 1024 * 1024; /* 64 MP cap */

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

    uint32_t width = 0;
    uint32_t height = 0;
    static_cast<void>(TIFFGetField(tif.get(), TIFFTAG_IMAGEWIDTH, &width));
    static_cast<void>(TIFFGetField(tif.get(), TIFFTAG_IMAGELENGTH, &height));

    if (width == 0 || height == 0)
    {
        return 0;
    }
    if (static_cast<uint64_t>(width) * static_cast<uint64_t>(height) >
        kMaxPixels)
    {
        return 0;
    }

    const auto npixels =
        static_cast<size_t>(width) * static_cast<size_t>(height);
    std::vector<uint32_t> raster(npixels, 0);

    /* Exercise all eight EXIF orientations. */
    for (int orientation = ORIENTATION_TOPLEFT;
         orientation <= ORIENTATION_LEFTBOT; ++orientation)
    {
        static_cast<void>(TIFFReadRGBAImageOriented(
            tif.get(), width, height, raster.data(), orientation, 0));
    }

    /* Low-level path: TIFFRGBAImageBegin + TIFFRGBAImageGet. */
    TIFFRGBAImage image{};
    std::array<char, 1024> emsg{};
    if (TIFFRGBAImageBegin(&image, tif.get(), 0, emsg.data()))
    {
        if (image.width > 0 && image.height > 0 &&
            static_cast<uint64_t>(image.width) *
                    static_cast<uint64_t>(image.height) <=
                kMaxPixels)
        {
            static_cast<void>(TIFFRGBAImageGet(&image, raster.data(),
                                               image.width, image.height));
        }
        TIFFRGBAImageEnd(&image);
    }

    return 0;
}
