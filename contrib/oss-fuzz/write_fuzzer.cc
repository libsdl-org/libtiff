// Copyright 2022 Google LLC
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
////////////////////////////////////////////////////////////////////////////////

// Fuzzer for TIFFWriteEncodedStrip() through the C++ stream interface.
//
// The image is written to a std::ostringstream with TIFFStreamOpen(), then
// read back from a std::istringstream, so each iteration runs the
// tif_stream.cxx output and input procedures. The strip payload is the rest
// of the fuzz input, of whatever length it happens to be: the byte count
// passed to TIFFWriteEncodedStrip() is not tied to the strip size, unlike in
// tiff_write_read_fuzzer.

#include <cstdarg>
#include <cstdint>
#include <sstream>
#include <vector>

#include <tiffio.h>
#include <tiffio.hxx>

#include <fuzzer/FuzzedDataProvider.h>

namespace
{

void silentHandler(const char *, const char *, va_list) {}

// Keep each image small: memory exhaustion is not the bug class under test.
const uint32_t kMaxWidth = 64;
const uint32_t kMaxLength = 64;

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *Data, size_t Size)
{
    if (Size < 5)
    {
        return 0;
    }

    TIFFSetErrorHandler(silentHandler);
    TIFFSetWarningHandler(silentHandler);

    FuzzedDataProvider fdp(Data, Size);
    const int config = fdp.ConsumeIntegralInRange(0, 2);
    const uint32_t width = fdp.ConsumeIntegralInRange<uint32_t>(1, kMaxWidth);
    const uint32_t length = fdp.ConsumeIntegralInRange<uint32_t>(1, kMaxLength);
    const uint32_t rows_per_strip =
        fdp.ConsumeIntegralInRange<uint32_t>(1, length);
    const uint32_t strip_choice = fdp.ConsumeIntegral<uint32_t>();
    std::vector<uint8_t> payload = fdp.ConsumeRemainingBytes<uint8_t>();
    if (payload.empty())
    {
        return 0;
    }

    std::ostringstream out;
    TIFF *tif = TIFFStreamOpen("write_fuzzer", &out);
    if (!tif)
    {
        return 0;
    }

    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rows_per_strip);
    switch (config)
    {
        case 0:
            // PackBits, 8-bit greyscale.
            TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_PACKBITS);
            TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
            TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
            TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
            break;
        case 1:
            // No compression, 8-bit greyscale.
            TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
            TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
            TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
            TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
            break;
        default:
            // PackBits, 8-bit RGB with one strip set per plane.
            TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_PACKBITS);
            TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
            TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
            TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_SEPARATE);
            break;
    }

    const uint32_t nstrips = TIFFNumberOfStrips(tif);
    const uint32_t strip = nstrips > 0 ? strip_choice % nstrips : 0;
    TIFFWriteEncodedStrip(tif, strip, payload.data(),
                          static_cast<tmsize_t>(payload.size()));
    TIFFClose(tif);

    // Read the strip back, to decode what the encoder produced.
    std::istringstream in(out.str());
    tif = TIFFStreamOpen("write_fuzzer", &in);
    if (!tif)
    {
        return 0;
    }
    const tmsize_t stripsize = TIFFStripSize(tif);
    if (stripsize > 0 && strip < TIFFNumberOfStrips(tif))
    {
        std::vector<uint8_t> buf(static_cast<size_t>(stripsize));
        TIFFReadEncodedStrip(tif, strip, buf.data(), stripsize);
    }
    TIFFClose(tif);

    return 0;
}
