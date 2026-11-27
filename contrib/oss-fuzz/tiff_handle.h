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

#ifndef TIFF_HANDLE_H
#define TIFF_HANDLE_H

#include <cstdio>
#include <memory>

#include <tiffio.h>

namespace tiff_fuzz
{

/* RAII helper for a FILE*: fclose() runs on every exit path. */
struct FileCloser
{
    void operator()(std::FILE *file) const noexcept
    {
        if (file != nullptr)
        {
            std::fclose(file);
        }
    }
};

using FileHandle = std::unique_ptr<std::FILE, FileCloser>;

/* RAII helper for a TIFF handle: TIFFClose() runs exactly once, on every
 * exit path, including early returns.  Using a smart pointer here removes
 * the need for a manual TIFFClose() at the end of every code path, which is
 * the usual source of leaked handles in fuzz harnesses. */
struct TiffCloser
{
    void operator()(TIFF *tif) const noexcept
    {
        if (tif != nullptr)
        {
            TIFFClose(tif);
        }
    }
};

using TiffHandle = std::unique_ptr<TIFF, TiffCloser>;

} // namespace tiff_fuzz

#endif /* TIFF_HANDLE_H */
