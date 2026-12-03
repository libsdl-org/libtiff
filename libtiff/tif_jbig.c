/*
 * Copyright (c) 1988-1997 Sam Leffler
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
 * TIFF Library.
 *
 * JBIG Compression Algorithm Support.
 * Contributed by Lee Howard <faxguy@deanox.com>
 *
 */

/**
 * @file tif_jbig.c
 * @brief Encode and decode complete single-strip JBIG image planes.
 */

#include "tiffiop.h"

#ifdef JBIG_SUPPORT
#ifdef __cplusplus
extern "C"
{
#endif
#include "jbig.h"
#ifdef __cplusplus
}
#endif

/**
 * @brief Require one strip for JBIG decoding.
 * @ingroup libtiff_private_jbig
 *
 * Checks the current logical strip count and diagnoses rejection. Does not
 * validate every sample/geometry constraint, allocate, access payload or
 * transfer ownership.
 *
 * @param[in] tif Non-NULL live JBIG handle whose strip count is checked.
 * @return One for exactly one strip, zero otherwise.
 */
static int JBIGSetupDecode(TIFF *tif)
{
    if (TIFFNumberOfStrips(tif) != 1)
    {
        TIFFErrorExtR(tif, "JBIG",
                      "Multistrip images not supported in decoder");
        return 0;
    }

    return 1;
}

/**
 * @brief Decode one complete JBIG plane into caller storage.
 * @ingroup libtiff_private_jbig
 *
 * May reverse raw input bits in place and optionally update BIE length
 * without checking that helper status. Creates a temporary dependency
 * decoder, decodes all raw input and frees it on every ordinary exit.
 * Dependency error clears requested output and diagnoses; a decoded image
 * smaller than the request warns and zero-pads, while a larger image, one
 * whose size is not representable as tmsize_t, or a missing decoded image is
 * diagnosed and clears requested output before rejection. Success copies
 * plane zero then consumes all raw bytes; failure can leave raw bytes
 * reversed or output changed. No caller ownership transfer or direct client
 * I/O.
 *
 * @param[in,out] tif Non-NULL live JBIG handle with coherent writable raw
 * storage and validated single-strip geometry; serialise access.
 * @param[out] buffer Borrowed writable size-byte output, disjoint from raw
 * input.
 * @param[in] size Nonnegative output byte extent; bytes beyond a shorter
 * decoded plane are zeroed.
 * @param[in] s Unused sample-plane argument.
 * @return One after accepted plane copy including short-image padding, zero
 * on dependency error or oversized decoded plane.
 */
static int JBIGDecode(TIFF *tif, uint8_t *buffer, tmsize_t size, uint16_t s)
{
    struct jbg_dec_state decoder;
    int decodeStatus = 0;
    unsigned char *pImage = NULL;
    unsigned long decodedSizeUL;
    uint64_t decodedSize64;
    tmsize_t decodedSize;
    (void)s;

    if (isFillOrder(tif, tif->tif_dir.td_fillorder))
    {
        TIFFReverseBits(tif->tif_rawcp, tif->tif_rawcc);
    }

    jbg_dec_init(&decoder);

#if defined(HAVE_JBG_NEWLEN)
    jbg_newlen(tif->tif_rawcp, (size_t)tif->tif_rawcc);
    /*
     * I do not check the return status of jbg_newlen because even if this
     * function fails it does not necessarily mean that decoding the image
     * will fail.  It is generally only needed for received fax images
     * that do not contain the actual length of the image in the BIE
     * header.  I do not log when an error occurs because that will cause
     * problems when converting JBIG encoded TIFF's to
     * PostScript.  As long as the actual image length is contained in the
     * BIE header jbg_dec_in should succeed.
     */
#endif /* HAVE_JBG_NEWLEN */

    decodeStatus = jbg_dec_in(&decoder, (unsigned char *)tif->tif_rawcp,
                              (size_t)tif->tif_rawcc, NULL);
    if (JBG_EOK != decodeStatus)
    {
        /*
         * XXX: JBG_EN constant was defined in pre-2.0 releases of the
         * JBIG-KIT. Since the 2.0 the error reporting functions were
         * changed. We will handle both cases here.
         */
        TIFFErrorExtR(tif, "JBIG", "Error (%d) decoding: %s", decodeStatus,
#if defined(JBG_EN)
                      jbg_strerror(decodeStatus, JBG_EN)
#else
                      jbg_strerror(decodeStatus)
#endif
        );
        if (size > 0)
        {
            memset(buffer, 0, (size_t)size);
        }
        jbg_dec_free(&decoder);
        return 0;
    }

    /* jbg_dec_getsize() returns unsigned long while the destination size is
     * tmsize_t. Down-casting the decoded size to tmsize_t for the bounds
     * compare turns oversize values negative, which bypasses the compare and
     * lets the copy/zeroing below write out of bounds. Compare in the
     * unsigned domain first and only then narrow to tmsize_t. The compare
     * uses a uint64_t local rather than casts so that it is not a
     * constant-range compare on LLP64, where unsigned long is 32 bits.
     */
    decodedSizeUL = jbg_dec_getsize(&decoder);
    decodedSize64 = decodedSizeUL;
    if (decodedSize64 > (uint64_t)TIFF_TMSIZE_T_MAX)
    {
        TIFFErrorExtR(tif, "JBIG",
                      "Decoded %lu bytes, which exceeds the maximum supported "
                      "size of %" TIFF_SSIZE_FORMAT " bytes",
                      decodedSizeUL, (tmsize_t)TIFF_TMSIZE_T_MAX);
        if (size > 0)
        {
            memset(buffer, 0, (size_t)size);
        }
        jbg_dec_free(&decoder);
        return 0;
    }
    decodedSize = (tmsize_t)decodedSizeUL;
    if (decodedSize > size)
    {
        TIFFErrorExtR(tif, "JBIG",
                      "Decoded %lu bytes, whereas %" TIFF_SSIZE_FORMAT
                      " were requested",
                      decodedSizeUL, size);
        if (size > 0)
        {
            memset(buffer, 0, (size_t)size);
        }
        jbg_dec_free(&decoder);
        return 0;
    }
    if (decodedSize < size)
    {
        memset(buffer + decodedSize, 0, (size_t)(size - decodedSize));
        TIFFWarningExtR(tif, "JBIG",
                        "Only decoded %lu bytes, whereas %" TIFF_SSIZE_FORMAT
                        " requested",
                        decodedSizeUL, size);
    }
    if (decodedSize > 0)
    {
        pImage = jbg_dec_getimage(&decoder, 0);
        if (pImage == NULL)
        {
            TIFFErrorExtR(tif, "JBIG", "JBIG decoder returned no image data");
            if (size > 0)
            {
                memset(buffer, 0, (size_t)size);
            }
            jbg_dec_free(&decoder);
            return 0;
        }
        _TIFFmemcpy(buffer, pImage, decodedSize);
    }
    jbg_dec_free(&decoder);

    tif->tif_rawcp += tif->tif_rawcc;
    tif->tif_rawcc = 0;

    return 1;
}

/**
 * @brief Require one strip for JBIG encoding.
 * @ingroup libtiff_private_jbig
 *
 * Checks the strip count and diagnoses rejection. Does not itself validate
 * sample depth, allocate or perform payload I/O. No ownership transfer.
 *
 * @param[in] tif Non-NULL live JBIG handle whose strip count is checked.
 * @return One for exactly one strip, zero otherwise.
 */
static int JBIGSetupEncode(TIFF *tif)
{
    if (TIFFNumberOfStrips(tif) != 1)
    {
        TIFFErrorExtR(tif, "JBIG",
                      "Multistrip images not supported in encoder");
        return 0;
    }

    return 1;
}

/**
 * @brief Copy JBIG output fragments into the buffered raw stream.
 * @ingroup libtiff_private_jbig
 *
 * Requires positive usable raw capacity, coherent cursor/counts and a cc
 * extent representable by tmsize_t. Copies borrowed bytes, advances cursors
 * and flushes full buffers. I/O/diagnostic side effects can leave partial
 * file data on failure. Does not retain input or transfer ownership.
 *
 * @param[in,out] tif Non-NULL live JBIG handle with coherent writable raw
 * storage and validated single-strip geometry; serialise access.
 * @param[in] pp Borrowed readable dependency output of cc bytes, valid only
 * during the call.
 * @param[in] cc Byte extent representable by tmsize_t with valid cursor
 * additions.
 * @param[in] s Unused sample-plane argument.
 * @return One after all bytes buffered/flushed, minus one on flush failure.
 */
static int JBIGCopyEncodedData(TIFF *tif, unsigned char *pp, size_t cc,
                               uint16_t s)
{
    (void)s;
    while (cc > 0)
    {
        tmsize_t n = (tmsize_t)cc;

        if (tif->tif_rawcc + n > tif->tif_rawdatasize)
        {
            n = tif->tif_rawdatasize - tif->tif_rawcc;
        }

        assert(n > 0);
        _TIFFmemcpy(tif->tif_rawcp, pp, n);
        tif->tif_rawcp += n;
        tif->tif_rawcc += n;
        pp += n;
        cc -= (size_t)n;
        if (tif->tif_rawcc >= tif->tif_rawdatasize && !TIFFFlushData1(tif))
        {
            return (-1);
        }
    }

    return (1);
}

/**
 * @brief Reverse and forward a dependency-produced JBIG output fragment.
 * @ingroup libtiff_private_jbig
 *
 * Borrows writable dependency output and the handle context. Reverses bits
 * when required then calls JBIGCopyEncodedData, ignoring its status because
 * this void callback has no error channel. Flush failures can diagnose and
 * mutate file/cache state without propagating to the outer encoder. No
 * retained output pointer or ownership transfer.
 *
 * @param[in,out] buffer Borrowed mutable dependency-produced output of len
 * bytes; not retained.
 * @param[in] len Mutable dependency output extent representable by
 * tmsize_t.
 * @param[in,out] userData Borrowed live TIFF handle supplied to the
 * dependency output callback.
 */
static void JBIGOutputBie(unsigned char *buffer, size_t len, void *userData)
{
    TIFF *tif = (TIFF *)userData;

    if (isFillOrder(tif, tif->tif_dir.td_fillorder))
    {
        TIFFReverseBits(buffer, (tmsize_t)len);
    }

    JBIGCopyEncodedData(tif, buffer, len, 0);
}

/**
 * @brief Encode a complete single-sample one-bit JBIG image plane.
 * @ingroup libtiff_private_jbig
 *
 * Validates bit depth, sample count and single-strip organisation, computes
 * a checked complete-plane extent and rejects short input. Creates a
 * temporary dependency encoder referencing caller bytes synchronously,
 * emits data through JBIGOutputBie and frees encoder state. Caller input is
 * not modified by this function. Output callback flush status is ignored,
 * so encoder success does not prove successful payload writes. No caller
 * ownership transfer; output/file changes are not transactional.
 *
 * @param[in,out] tif Non-NULL live JBIG handle with coherent writable raw
 * storage; geometry is checked here. Serialise access.
 * @param[in] buffer Borrowed readable complete image plane of at least size
 * bytes.
 * @param[in] size Byte count available in buffer; must be at least the
 * complete plane size.
 * @param[in] s Unused sample-plane argument.
 * @return One after dependency encoding returns, zero on explicit
 * input/extent validation failure; callback I/O errors are not reflected.
 * An empty (zero-width or zero-length) plane returns zero without a
 * diagnostic.
 */
static int JBIGEncode(TIFF *tif, uint8_t *buffer, tmsize_t size, uint16_t s)
{
    static const char module[] = "JBIG";
    TIFFDirectory *dir = &tif->tif_dir;
    struct jbg_enc_state encoder;
    uint64_t rowbytes64;
    uint64_t required64;
    tmsize_t required;

    (void)s;

    if (dir->td_bitspersample != 1 || dir->td_samplesperpixel != 1)
    {
        TIFFErrorExtR(tif, module,
                      "JBIG encoder supports only single-sample 1-bit image "
                      "planes");
        return 0;
    }

    if (TIFFNumberOfStrips(tif) != 1)
    {
        TIFFErrorExtR(tif, module,
                      "Multistrip images not supported in encoder");
        return 0;
    }

    rowbytes64 = TIFFhowmany8_64(dir->td_imagewidth);
    required64 = _TIFFMultiply64(tif, rowbytes64, dir->td_imagelength, module);
    required = _TIFFCastUInt64ToSSize(tif, required64, module);
    if (required == 0)
    {
        return 0;
    }
    if (size < required)
    {
        TIFFErrorExtR(tif, module,
                      "Application buffer too small for JBIG source image "
                      "plane: got %" TIFF_SSIZE_FORMAT
                      " bytes, need %" TIFF_SSIZE_FORMAT,
                      size, required);
        return 0;
    }

    jbg_enc_init(&encoder, dir->td_imagewidth, dir->td_imagelength, 1, &buffer,
                 JBIGOutputBie, tif);
    /*
     * jbg_enc_out does the "real" encoding.  As data is encoded,
     * JBIGOutputBie is called, which writes the data to the directory.
     */
    jbg_enc_out(&encoder);
    jbg_enc_free(&encoder);

    return 1;
}

int TIFFInitJBIG(TIFF *tif, int scheme)
{
    (void)scheme;
    assert(scheme == COMPRESSION_JBIG);

    /*
     * These flags are set so the JBIG Codec can control when to reverse
     * bits and when not to and to allow the jbig decoder and bit reverser
     * to write to memory when necessary.
     *
     * Clearing TIFF_MAPPED does not unmap tif_base. TIFFCleanup() calls
     * tif_unmapproc only while TIFF_MAPPED is set, so a view mapped when the
     * file was opened is never released (known defect; behaviour unchanged).
     */
    tif->tif_flags |= TIFF_NOBITREV;
    tif->tif_flags &= ~TIFF_MAPPED;
    /* We may have read from a previous IFD and thus set TIFF_BUFFERMMAP and
     * cleared TIFF_MYBUFFER. It is necessary to restore them to their initial
     * value to be consistent with the state of a non-memory mapped file.
     */
    if (tif->tif_flags & TIFF_BUFFERMMAP)
    {
        tif->tif_rawdata = NULL;
        tif->tif_rawdatasize = 0;
        tif->tif_flags &= ~TIFF_BUFFERMMAP;
        tif->tif_flags |= TIFF_MYBUFFER;
    }

    /* Setup the function pointers for encode, decode, and cleanup. */
    tif->tif_setupdecode = JBIGSetupDecode;
    tif->tif_decodestrip = JBIGDecode;

    tif->tif_setupencode = JBIGSetupEncode;
    tif->tif_encodestrip = JBIGEncode;

    return 1;
}

#endif /* JBIG_SUPPORT */
