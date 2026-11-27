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

/* Fuzz harness for the libtiff codec round-trip (encode -> decode) paths.
 *
 * The existing fuzzers only exercise the decode side.  This harness uses
 * fuzz input to drive TIFFWriteEncodedStrip() followed by
 * TIFFReadEncodedStrip(), exercising the full codec encode+decode pipeline
 * for every built-in compression type:
 *
 *   COMPRESSION_NONE, COMPRESSION_LZW, COMPRESSION_DEFLATE,
 *   COMPRESSION_PACKBITS, COMPRESSION_ADOBE_DEFLATE
 *
 * Memory-safety issues in the compression code (integer overflows in the
 * output size estimation, out-of-bounds writes in the pack/unpack routines)
 * are only reachable through the write path and were previously uncovered.
 *
 * The intermediate file is created in the platform temporary directory with
 * a unique name, so that parallel fuzzing instances cannot collide, and it
 * is removed again on every exit path.
 */

#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include <fuzzer/FuzzedDataProvider.h>

#include <tiffio.h>

#include "tiff_handle.h"

namespace fs = std::filesystem;

static constexpr uint16_t kCodecs[] = {
    COMPRESSION_NONE,     COMPRESSION_LZW,           COMPRESSION_DEFLATE,
    COMPRESSION_PACKBITS, COMPRESSION_ADOBE_DEFLATE,
};

static constexpr size_t kNumCodecs = std::size(kCodecs);
static constexpr tmsize_t kMaxStripSize = 64 * 1024 * 1024;

/* Unique per call, and unique across processes, so that concurrent fuzzing
 * instances never write to the same file. */
static fs::path MakeTemporaryFile()
{
    static std::atomic<uint64_t> counter{0};
    std::random_device random;
    const auto entropy = random();
    const auto sequence = counter.fetch_add(1);
    std::string name = "tiff_roundtrip_";
    name += std::to_string(entropy);
    name += "_";
    name += std::to_string(sequence);
    name += ".tif";
    return fs::temp_directory_path() / name;
}

static void DummyHandler(const char *, const char *, va_list) {}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    TIFFSetErrorHandler(DummyHandler);
    TIFFSetWarningHandler(DummyHandler);

    if (size < 8)
    {
        return 0;
    }

    FuzzedDataProvider provider(data, size);

    const uint16_t compression =
        kCodecs[provider.ConsumeIntegralInRange<size_t>(0, kNumCodecs - 1)];
    const uint32_t width = provider.ConsumeIntegralInRange<uint32_t>(1, 256);
    const uint32_t height = provider.ConsumeIntegralInRange<uint32_t>(1, 256);

    std::vector<uint8_t> pixels = provider.ConsumeRemainingBytes<uint8_t>();
    const auto needed =
        static_cast<size_t>(width) * static_cast<size_t>(height);
    pixels.resize(needed, 0);

    /* --- Write side --- */
    const fs::path tempfile = MakeTemporaryFile();
    {
        tiff_fuzz::TiffHandle wtif(TIFFOpen(tempfile.string().c_str(), "w"));
        if (!wtif)
        {
            return 0;
        }

        static_cast<void>(TIFFSetField(wtif.get(), TIFFTAG_IMAGEWIDTH, width));
        static_cast<void>(
            TIFFSetField(wtif.get(), TIFFTAG_IMAGELENGTH, height));
        static_cast<void>(TIFFSetField(wtif.get(), TIFFTAG_SAMPLESPERPIXEL,
                                       static_cast<uint16_t>(1)));
        static_cast<void>(TIFFSetField(wtif.get(), TIFFTAG_BITSPERSAMPLE,
                                       static_cast<uint16_t>(8)));
        static_cast<void>(
            TIFFSetField(wtif.get(), TIFFTAG_ROWSPERSTRIP, height));
        static_cast<void>(TIFFSetField(wtif.get(), TIFFTAG_PLANARCONFIG,
                                       PLANARCONFIG_CONTIG));
        static_cast<void>(TIFFSetField(wtif.get(), TIFFTAG_PHOTOMETRIC,
                                       PHOTOMETRIC_MINISBLACK));
        static_cast<void>(
            TIFFSetField(wtif.get(), TIFFTAG_COMPRESSION, compression));

        static_cast<void>(TIFFWriteEncodedStrip(wtif.get(), 0, pixels.data(),
                                                static_cast<tmsize_t>(needed)));
    }

    /* --- Read side --- */
    {
        tiff_fuzz::TiffHandle rtif(TIFFOpen(tempfile.string().c_str(), "r"));
        if (rtif)
        {
            const tmsize_t stripsize = TIFFStripSize(rtif.get());
            if (stripsize > 0 && stripsize <= kMaxStripSize)
            {
                const auto buffer =
                    std::make_unique<uint8_t[]>(static_cast<size_t>(stripsize));
                static_cast<void>(TIFFReadEncodedStrip(
                    rtif.get(), 0, buffer.get(), stripsize));
            }
        }
    }

    std::error_code ignored;
    fs::remove(tempfile, ignored);

    return 0;
}
