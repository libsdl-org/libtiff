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
 * @brief Prepare JBIG decoding.
 * @ingroup libtiff_private_jbig
 *
 * Each strip is decoded as a complete, independent BIE, so any number of
 * strips is accepted.  Does not validate sample/geometry constraints,
 * allocate, access payload or transfer ownership.
 *
 * @param[in] tif Non-NULL live JBIG handle.
 * @return One unconditionally.
 */
static int JBIGSetupDecode(TIFF *tif)
{
    (void)tif;
    return 1;
}

/**
 * @brief Decide whether a raw BIE or T.43 BCIE is stored bit-reversed.
 * @ingroup libtiff_private_jbig
 *
 * For Compression=10 the strip is a T.43 BCIE, which starts with the
 * X'FFA8' marker, and the order is taken from that marker in the same way.
 *
 * A BIE starts with the BIH bytes DL, D, P and a zero fill byte, and a
 * bilevel image has P = 1, which reads 0x80 when bit-reversed.  When those
 * bytes identify the order it is taken from the data: libtiff releases
 * before this check wrote BIEs bit-reversed under FillOrder=1 and in normal
 * order under FillOrder=2 (the inverse of the FillOrder definition, issue
 * #894), while TIFF-FX writers follow the definition, and both kinds of
 * file must be read.  Otherwise the FillOrder decides, as for other codecs.
 * Reads only the first four raw bytes; no diagnostics or side effects.
 *
 * @param[in] tif Non-NULL live JBIG handle whose raw strip data is loaded.
 * @return Nonzero when the raw data must be bit-reversed before decoding.
 */
static int JBIGIsBitReversed(TIFF *tif)
{
    const uint8_t *bih = tif->tif_rawcp;

    if (tif->tif_dir.td_compression == COMPRESSION_T43)
    {
        /* A T.43 BCIE starts with the X'FFA8' marker; 0xA8 reversed is
         * 0x15. */
        if (tif->tif_rawcc >= 2 && bih[0] == 0xFF)
        {
            if (bih[1] == 0xA8)
            {
                return 0;
            }
            if (bih[1] == 0x15)
            {
                return 1;
            }
        }
    }
    else if (tif->tif_rawcc >= 4 && bih[0] == 0 && bih[3] == 0)
    {
        if (bih[2] == 0x01)
        {
            return 0;
        }
        if (bih[2] == 0x80)
        {
            return 1;
        }
    }
    return !isFillOrder(tif, tif->tif_dir.td_fillorder);
}

/**
 * @brief Read the image size from a BIH before decoding.
 * @ingroup libtiff_private_jbig
 *
 * The BIH holds DL, D, P, a fill byte, then XD and YD as big-endian
 * 32-bit values.  jbig-kit allocates the image from these before decoding
 * it, so callers check them against the strip first.  Call after
 * jbg_newlen(), which replaces an unknown YD.  No side effects.
 *
 * @param[in] bie Borrowed BIE bytes in normal bit order.
 * @param[in] len Number of bytes in bie.
 * @param[out] planes Number of bit planes (P).
 * @param[out] width Image width (XD).
 * @param[out] height Image height (YD).
 * @return One when a complete BIH is present, zero otherwise.
 */
static int JBIGReadBIHSize(const uint8_t *bie, size_t len, unsigned int *planes,
                           uint32_t *width, uint32_t *height)
{
    if (len < 20)
    {
        return 0;
    }
    *planes = bie[2];
    *width = ((uint32_t)bie[4] << 24) | ((uint32_t)bie[5] << 16) |
             ((uint32_t)bie[6] << 8) | bie[7];
    *height = ((uint32_t)bie[8] << 24) | ((uint32_t)bie[9] << 16) |
              ((uint32_t)bie[10] << 8) | bie[11];
    return 1;
}

/**
 * @brief Decode one complete JBIG plane into caller storage.
 * @ingroup libtiff_private_jbig
 *
 * Reverses raw input bits in place when JBIGIsBitReversed() says the BIE is
 * stored bit-reversed, and optionally updates the BIE length. A BIE with
 * more than one bit plane, or larger than the request, is rejected before
 * decoding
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

    if (JBIGIsBitReversed(tif))
    {
        TIFFReverseBits(tif->tif_rawcp, tif->tif_rawcc);
    }

    jbg_dec_init(&decoder);

#ifdef HAVE_JBG_NEWLEN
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

    /* Refuse, before jbig-kit allocates it, an image that cannot fit.
     * jbig-kit allocates every plane, but only plane 0 is returned, and
     * T.85 and libtiff's encoder both use a single plane. */
    {
        unsigned int bihPlanes;
        uint32_t bihWidth, bihHeight;
        int fits = 1;
        if (JBIGReadBIHSize(tif->tif_rawcp, (size_t)tif->tif_rawcc, &bihPlanes,
                            &bihWidth, &bihHeight))
        {
            if (bihPlanes != 1)
            {
                TIFFErrorExtR(tif, "JBIG",
                              "JBIG data with %u bit planes is not supported",
                              bihPlanes);
                fits = 0;
            }
            else if ((uint64_t)TIFFhowmany8_32(bihWidth) * bihHeight >
                     (uint64_t)size)
            {
                TIFFErrorExtR(tif, "JBIG",
                              "%" PRIu32 "x%" PRIu32
                              " image does not fit in %" TIFF_SSIZE_FORMAT
                              " bytes",
                              bihWidth, bihHeight, size);
                fits = 0;
            }
        }
        if (!fits)
        {
            if (size > 0)
            {
                memset(buffer, 0, (size_t)size);
            }
            jbg_dec_free(&decoder);
            return 0;
        }
    }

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
#ifdef JBG_EN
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

/** @brief T.43 image type: one bit per colour, RGB. */
#define T43_TYPE_RGB 0
/** @brief T.43 image type: one bit per colour, CMY. */
#define T43_TYPE_CMY 1
/** @brief T.43 image type: one bit per colour, CMYK. */
#define T43_TYPE_CMYK 2
/** @brief T.43 image type: palette colour with an 8-bit colour table. */
#define T43_TYPE_PALETTE 16
/** @brief T.43 image type: palette colour with a 12-bit colour table. */
#define T43_TYPE_PALETTE12 17
/** @brief T.43 image type: grey-scale (L*), Gray-coded. */
#define T43_TYPE_GREY 32
/** @brief T.43 image type: continuous-tone colour (L*a*b*), Gray-coded. */
#define T43_TYPE_COLOUR 48

/**
 * @brief Layout of a T.43 image, from the G3FAX0 entry of its BCIH.
 * @ingroup libtiff_private_jbig
 */
typedef struct
{
    /** @brief Offset of the BIE from the start of the BCIE. */
    tmsize_t bie;
    /** @brief Number of colour components (samples per pixel). */
    uint16_t samples;
    /** @brief Bit planes per component, all equal. */
    uint16_t bits;
    /** @brief Nonzero when components are Gray-coded. */
    int graycode;
} T43Layout;

/**
 * @brief Parse a T.43 BCIH and check it against the TIFF directory.
 * @ingroup libtiff_private_jbig
 *
 * The BCIH is the X'FFA8' marker followed by entries, each an X'FFE1'
 * (two-octet length) or X'FFE3' (four-octet length) marker, a length that
 * counts itself, and a six-octet "G3FAX"/"G4FAX" identifier whose last
 * octet numbers the entry.  The mandatory G3FAX0 entry gives the version,
 * resolution, coding method (0: JBIG), image type and number of bits; the
 * ECIH entry (number 255) ends the header and is followed by the BIE.
 * Other entries (gamut, illuminant, colour table) are skipped.  The image
 * type and bit counts must describe the directory's SamplesPerPixel and
 * BitsPerSample, with at most 12 bits per component as in RFC 3949.  Every read
 * is bounded by size.  Diagnoses failure; no allocation.
 *
 * @param[in] tif Non-NULL live handle, for its directory and diagnostics.
 * @param[in] data Borrowed BCIE bytes in normal bit order.
 * @param[in] size Number of bytes in data.
 * @param[out] layout Caller storage, filled on success.
 * @return One on success, zero on a malformed or unsupported header.
 */
static int JBIGParseT43Header(TIFF *tif, const uint8_t *data, tmsize_t size,
                              T43Layout *layout)
{
    static const char module[] = "T.43";
    const TIFFDirectory *td = &tif->tif_dir;
    uint64_t pos = 2;
    int have_g3fax0 = 0;
    uint8_t type = 0;
    uint8_t nbits[4] = {0, 0, 0, 0};

    if (size < 2 || data[0] != 0xFF || data[1] != 0xA8)
    {
        TIFFErrorExtR(tif, module, "Missing BCIH marker");
        return 0;
    }
    for (;;)
    {
        uint64_t length;
        uint64_t lengthsize;
        uint64_t idpos;
        uint8_t number;

        if (pos + 2 > (uint64_t)size || data[pos] != 0xFF ||
            (data[pos + 1] != 0xE1 && data[pos + 1] != 0xE3))
        {
            TIFFErrorExtR(tif, module, "Malformed BCIH entry");
            return 0;
        }
        lengthsize = data[pos + 1] == 0xE1 ? 2 : 4;
        if (pos + 2 + lengthsize > (uint64_t)size)
        {
            TIFFErrorExtR(tif, module, "Truncated BCIH entry");
            return 0;
        }
        length = 0;
        for (uint64_t i = 0; i < lengthsize; i++)
        {
            length = (length << 8) | data[pos + 2 + i];
        }
        idpos = pos + 2 + lengthsize;
        if (length < lengthsize + 6 || pos + 2 + length > (uint64_t)size)
        {
            TIFFErrorExtR(tif, module, "Truncated BCIH entry");
            return 0;
        }
        if (data[idpos] != 'G' ||
            (data[idpos + 1] != '3' && data[idpos + 1] != '4') ||
            data[idpos + 2] != 'F' || data[idpos + 3] != 'A' ||
            data[idpos + 4] != 'X')
        {
            TIFFErrorExtR(tif, module, "Unknown BCIH entry identifier");
            return 0;
        }
        number = data[idpos + 5];
        if (number == 0)
        {
            const uint8_t *e = data + idpos + 6;
            if (length - lengthsize - 6 < 10)
            {
                TIFFErrorExtR(tif, module, "Truncated G3FAX0 entry");
                return 0;
            }
            /* version(2) resolution(2) coding(1) type(1) bits(4) */
            if (e[4] != 0)
            {
                TIFFErrorExtR(tif, module, "Unsupported coding method %u",
                              (unsigned)e[4]);
                return 0;
            }
            type = e[5];
            memcpy(nbits, e + 6, 4);
            have_g3fax0 = 1;
        }
        pos += 2 + length;
        if (number == 255)
        {
            break; /* ECIH: the BIE follows */
        }
    }
    if (!have_g3fax0)
    {
        TIFFErrorExtR(tif, module, "Missing G3FAX0 entry");
        return 0;
    }

    layout->bie = (tmsize_t)pos;
    layout->graycode = 0;
    switch (type)
    {
        case T43_TYPE_RGB:
        case T43_TYPE_CMY:
            layout->samples = 3;
            layout->bits = 1;
            break;
        case T43_TYPE_CMYK:
            layout->samples = 4;
            layout->bits = 1;
            break;
        case T43_TYPE_PALETTE:
        case T43_TYPE_PALETTE12:
            layout->samples = 1;
            layout->bits = nbits[0];
            break;
        case T43_TYPE_GREY:
            layout->samples = 1;
            layout->bits = nbits[0];
            layout->graycode = 1;
            break;
        case T43_TYPE_COLOUR:
            if (nbits[1] != nbits[0] || nbits[2] != nbits[0])
            {
                TIFFErrorExtR(tif, module,
                              "Components with different numbers of bits "
                              "(%u, %u, %u) are not supported",
                              (unsigned)nbits[0], (unsigned)nbits[1],
                              (unsigned)nbits[2]);
                return 0;
            }
            layout->samples = 3;
            layout->bits = nbits[0];
            layout->graycode = 1;
            break;
        default:
            TIFFErrorExtR(tif, module, "Unsupported image type %u",
                          (unsigned)type);
            return 0;
    }
    /* RFC 3949 limits Profile L to 12 bits per sample.  Up to that the
     * samples are a packed bit stream, which needs no byte swapping. */
    if (layout->bits < 1 || layout->bits > 12)
    {
        TIFFErrorExtR(tif, module,
                      "%u bits per component is not supported (TIFF-FX "
                      "allows at most 12)",
                      (unsigned)layout->bits);
        return 0;
    }
    if (layout->samples != td->td_samplesperpixel ||
        layout->bits != td->td_bitspersample ||
        td->td_planarconfig != PLANARCONFIG_CONTIG)
    {
        TIFFErrorExtR(
            tif, module,
            "Image type %u with %u bits per component does not "
            "match SamplesPerPixel %" PRIu16 ", BitsPerSample %" PRIu16
            " and PlanarConfiguration %" PRIu16,
            (unsigned)type, (unsigned)layout->bits, td->td_samplesperpixel,
            td->td_bitspersample, td->td_planarconfig);
        return 0;
    }
    return 1;
}

/**
 * @brief Decode one T.43 (TIFF-FX Profile L) strip.
 * @ingroup libtiff_private_jbig
 *
 * The strip holds one BCIE: a BCIH, one BIE with a bit plane per bit of
 * each colour component, and an X'FFA9' end marker.  After any bit
 * reversal, parses the BCIH with JBIGParseT43Header(), decodes the BIE with
 * jbig-kit, after checking the BIH's size against the strip so that
 * jbig-kit never allocates more than the strip needs, and rebuilds
 * pixel-interleaved samples: the planes hold each
 * component's bits from most to least significant, components in order,
 * and grey and continuous-tone components are Gray-decoded.  The image must
 * be ImageWidth wide and no taller than the strip; a shorter image warns
 * and zero-pads, as for JBIG.  Failures diagnose and clear the requested
 * output.  Reverses raw bytes in place; allocates only decoder state, freed
 * on return.
 *
 * @param[in,out] tif Non-NULL live handle with the strip's raw data loaded.
 * @param[out] buffer Borrowed writable size-byte output.
 * @param[in] size Output byte extent, a whole number of scanlines.
 * @param[in] s Unused sample-plane argument.
 * @return One on success, zero on failure.
 */
static int JBIGDecodeT43(TIFF *tif, uint8_t *buffer, tmsize_t size, uint16_t s)
{
    static const char module[] = "T.43";
    struct jbg_dec_state decoder;
    T43Layout layout;
    const tmsize_t scanline = TIFFScanlineSize(tif);
    uint8_t *bie;
    size_t bielen;
    size_t consumed = 0;
    int status;
    unsigned long width, height, rowbytes;
    uint32_t rows;
    unsigned int planes;
    const unsigned char *plane[48];
    (void)s;

    if (size > 0)
    {
        memset(buffer, 0, (size_t)size);
    }
    if (JBIGIsBitReversed(tif))
    {
        TIFFReverseBits(tif->tif_rawcp, tif->tif_rawcc);
    }
    if (scanline <= 0 ||
        !JBIGParseT43Header(tif, tif->tif_rawcp, tif->tif_rawcc, &layout))
    {
        return 0;
    }
    planes = (unsigned int)layout.samples * layout.bits;
    bie = tif->tif_rawcp + layout.bie;
    bielen = (size_t)(tif->tif_rawcc - layout.bie);

    rows = (uint32_t)(size / scanline);
#ifdef HAVE_JBG_NEWLEN
    /* Only needed for VLENGTH=1 streams; see JBIGDecode(). */
    jbg_newlen(bie, bielen);
#endif
    /* Refuse, before jbig-kit allocates it, an image that cannot fit. */
    {
        unsigned int bihPlanes = 0;
        uint32_t bihWidth = 0, bihHeight = 0;
        if (!JBIGReadBIHSize(bie, bielen, &bihPlanes, &bihWidth, &bihHeight) ||
            bihPlanes != planes || bihWidth != tif->tif_dir.td_imagewidth ||
            bihHeight > rows)
        {
            TIFFErrorExtR(tif, module,
                          "%" PRIu32 "x%" PRIu32 " image with %u planes does "
                          "not fit a %" PRIu32 "x%" PRIu32
                          " strip with %u planes",
                          bihWidth, bihHeight, bihPlanes,
                          tif->tif_dir.td_imagewidth, rows, planes);
            return 0;
        }
    }
    jbg_dec_init(&decoder);
    status = jbg_dec_in(&decoder, bie, bielen, &consumed);
    if (status != JBG_EOK)
    {
        TIFFErrorExtR(tif, module, "Error (%d) decoding: %s", status,
#ifdef JBG_EN
                      jbg_strerror(status, JBG_EN)
#else
                      jbg_strerror(status)
#endif
        );
        jbg_dec_free(&decoder);
        return 0;
    }
    width = jbg_dec_getwidth(&decoder);
    height = jbg_dec_getheight(&decoder);
    if ((unsigned int)jbg_dec_getplanes(&decoder) != planes ||
        width != tif->tif_dir.td_imagewidth || height > rows)
    {
        TIFFErrorExtR(tif, module,
                      "Decoded %lux%lu image with %d planes does not fit a "
                      "%" PRIu32 "x%" PRIu32 " strip with %u planes",
                      width, height, jbg_dec_getplanes(&decoder),
                      tif->tif_dir.td_imagewidth, rows, planes);
        jbg_dec_free(&decoder);
        return 0;
    }
    if (height < rows)
    {
        TIFFWarningExtR(tif, module,
                        "Only decoded %lu rows, whereas %" PRIu32
                        " were requested",
                        height, rows);
    }

    /* At most 3 components of 16 bits or 4 of 1 bit. */
    for (unsigned int p = 0; p < planes; p++)
    {
        plane[p] = jbg_dec_getimage(&decoder, (int)p);
        if (plane[p] == NULL)
        {
            TIFFErrorExtR(tif, module, "JBIG decoder returned no image data");
            jbg_dec_free(&decoder);
            return 0;
        }
    }
    rowbytes = (width + 7) / 8;
    for (unsigned long y = 0; y < height; y++)
    {
        uint8_t *out = buffer + (tmsize_t)y * scanline;
        uint64_t bitpos = 0;
        for (unsigned long x = 0; x < width; x++)
        {
            const unsigned long byte = y * rowbytes + x / 8;
            const unsigned int shift = 7 - (unsigned int)(x % 8);
            for (unsigned int c = 0; c < layout.samples; c++)
            {
                unsigned int value = 0;
                unsigned int prev = 0;
                for (unsigned int b = 0; b < layout.bits; b++)
                {
                    /* plane[] is set above for every index below planes,
                     * which is samples * bits; the analyser cannot relate
                     * the product to the loop bounds. */
                    /* NOLINTBEGIN(clang-analyzer-core.NullDereference) */
                    unsigned int bit =
                        (plane[c * layout.bits + b][byte] >> shift) & 1;
                    /* NOLINTEND(clang-analyzer-core.NullDereference) */
                    if (layout.graycode)
                    {
                        bit ^= prev; /* a(i) = b(i) XOR a(i-1) */
                        prev = bit;
                    }
                    value = (value << 1) | bit;
                }
                for (unsigned int b = layout.bits; b > 0; b--, bitpos++)
                {
                    if ((value >> (b - 1)) & 1)
                    {
                        out[bitpos >> 3] |= (uint8_t)(0x80 >> (bitpos & 7));
                    }
                }
            }
        }
    }
    jbg_dec_free(&decoder);

    tif->tif_rawcp += tif->tif_rawcc;
    tif->tif_rawcc = 0;
    return 1;
}

/**
 * @brief Reject encoding of TIFF-FX T.85 JBIG and T.43 data.
 * @ingroup libtiff_private_jbig
 *
 * Only decoding of Compression=9 and 10 is supported: the encoder does not
 * restrict its output to the T.85 profile and does not write T.43.
 * Diagnoses and fails.
 *
 * @param[in] tif Non-NULL live handle.
 * @return Zero unconditionally.
 */
static int JBIGTiffFxSetupEncode(TIFF *tif)
{
    TIFFErrorExtR(tif, "JBIG", "%s encoding is not supported",
                  tif->tif_dir.td_compression == COMPRESSION_T43 ? "T.43"
                                                                 : "T.85 JBIG");
    return 0;
}

int TIFFInitJBIG(TIFF *tif, int scheme)
{
    assert(scheme == COMPRESSION_JBIG || scheme == COMPRESSION_T85 ||
           scheme == COMPRESSION_T43);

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
    tif->tif_decodestrip =
        scheme == COMPRESSION_T43 ? JBIGDecodeT43 : JBIGDecode;

    if (scheme == COMPRESSION_T85 || scheme == COMPRESSION_T43)
    {
        tif->tif_setupencode = JBIGTiffFxSetupEncode;
    }
    else
    {
        tif->tif_setupencode = JBIGSetupEncode;
        tif->tif_encodestrip = JBIGEncode;
    }

    return 1;
}

#endif /* JBIG_SUPPORT */
