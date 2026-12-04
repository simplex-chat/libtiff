/*
 * Copyright (c) 2026, Omar Habra of Apex Security Research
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
 * TIFF Library
 *
 * Defensive regression tests covering:
 * - overflow-checked allocation sizing in TIFFGetConfiguredCODECs(),
 *   TIFFRGBAImage colormap/BWmap/PALmap/Map setup, LZW, and LogLuv;
 * - unaligned and byte-swapped horizontal predictor encoding/decoding
 *   (16-, 32-, and 64-bit, single- and multi-channel);
 * - Group 4 (Fax4) and NeXT decoder bounds and state handling.
 */

#include "tif_config.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#include "tiffio.h"

#define TEST_FILENAME "test_hardening_guards.tif"

static int dummy_codec_init(TIFF *tif, int scheme)
{
    (void)tif;
    (void)scheme;
    return 1;
}

static int test_configured_codecs(void)
{
    TIFFCodec *codecs;
    TIFFCodec *reg;
    int found_none = 0;
    int found_custom = 0;
    size_t i;

    codecs = TIFFGetConfiguredCODECs();
    if (codecs == NULL)
    {
        fprintf(stderr, "TIFFGetConfiguredCODECs() returned NULL\n");
        return 1;
    }
    for (i = 0; codecs[i].name != NULL; i++)
    {
        if (codecs[i].scheme == COMPRESSION_NONE)
        {
            found_none = 1;
        }
    }
    _TIFFfree(codecs);
    if (!found_none)
    {
        fprintf(stderr, "COMPRESSION_NONE missing from configured codecs\n");
        return 1;
    }

    reg = TIFFRegisterCODEC(65001, "TestHardeningCodec", dummy_codec_init);
    if (reg == NULL)
    {
        fprintf(stderr, "TIFFRegisterCODEC() failed\n");
        return 1;
    }
    codecs = TIFFGetConfiguredCODECs();
    TIFFUnRegisterCODEC(reg);
    if (codecs == NULL)
    {
        fprintf(stderr, "TIFFGetConfiguredCODECs() failed after register\n");
        return 1;
    }
    for (i = 0; codecs[i].name != NULL; i++)
    {
        if (codecs[i].scheme == 65001)
        {
            found_custom = 1;
        }
    }
    _TIFFfree(codecs);
    if (!found_custom)
    {
        fprintf(stderr, "Registered codec missing from configured codecs\n");
        return 1;
    }
    return 0;
}

static int test_predictor_case(const char *mode, uint16_t bps, uint16_t spp)
{
    const uint32_t width = 7;
    const uint32_t height = 3;
    const size_t sample_bytes = (size_t)(bps / 8);
    const size_t row_bytes = (size_t)width * (size_t)spp * sample_bytes;
    const size_t total_bytes = row_bytes * (size_t)height;
    uint8_t *raw_in;
    uint8_t *raw_out;
    uint8_t *in_buf;
    uint8_t *out_buf;
    TIFF *tif;
    size_t i;

    if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        return 0;
    }

    /* Deliberately shift working pointers by +1 byte to exercise unaligned
     * storage under UBSan (-fsanitize=alignment). */
    raw_in = (uint8_t *)malloc(total_bytes + 16);
    raw_out = (uint8_t *)malloc(total_bytes + 16);
    if (raw_in == NULL || raw_out == NULL)
    {
        free(raw_in);
        free(raw_out);
        return 1;
    }
    in_buf = raw_in + 1;
    out_buf = raw_out + 1;
    for (i = 0; i < total_bytes; i++)
    {
        in_buf[i] = (uint8_t)((i * 73U + 19U) & 0xffU);
    }
    memset(out_buf, 0xaa, total_bytes);

    tif = TIFFOpen(TEST_FILENAME, mode);
    if (tif == NULL)
    {
        free(raw_in);
        free(raw_out);
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, height);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, spp);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                 spp == 3 ? PHOTOMETRIC_RGB : PHOTOMETRIC_MINISBLACK);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_LZW);
    TIFFSetField(tif, TIFFTAG_PREDICTOR, PREDICTOR_HORIZONTAL);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, height);
    if (TIFFWriteEncodedStrip(tif, 0, in_buf, (tmsize_t)total_bytes) !=
        (tmsize_t)total_bytes)
    {
        fprintf(stderr, "Write failed (mode=%s bps=%u spp=%u)\n", mode,
                (unsigned)bps, (unsigned)spp);
        TIFFClose(tif);
        free(raw_in);
        free(raw_out);
        return 1;
    }
    TIFFClose(tif);

    tif = TIFFOpen(TEST_FILENAME, "r");
    if (tif == NULL)
    {
        free(raw_in);
        free(raw_out);
        return 1;
    }
    if (TIFFReadEncodedStrip(tif, 0, out_buf, (tmsize_t)total_bytes) !=
        (tmsize_t)total_bytes)
    {
        fprintf(stderr, "Read failed (mode=%s bps=%u spp=%u)\n", mode,
                (unsigned)bps, (unsigned)spp);
        TIFFClose(tif);
        free(raw_in);
        free(raw_out);
        return 1;
    }
    TIFFClose(tif);

    if (memcmp(in_buf, out_buf, total_bytes) != 0)
    {
        fprintf(stderr, "Mismatch (mode=%s bps=%u spp=%u)\n", mode,
                (unsigned)bps, (unsigned)spp);
        free(raw_in);
        free(raw_out);
        return 1;
    }

    free(raw_in);
    free(raw_out);
    return 0;
}

static int test_predictor_horizontal_encode_decode(void)
{
    static const char *const modes[] = {"wl", "wb"};
    static const uint16_t depths[] = {8, 16, 32, 64};
    static const uint16_t spps[] = {1, 3};
    size_t m;
    size_t d;
    size_t s;

    for (m = 0; m < sizeof(modes) / sizeof(modes[0]); m++)
    {
        for (d = 0; d < sizeof(depths) / sizeof(depths[0]); d++)
        {
            for (s = 0; s < sizeof(spps) / sizeof(spps[0]); s++)
            {
                if (test_predictor_case(modes[m], depths[d], spps[s]) != 0)
                {
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int test_getimage_and_alloc_limits(void)
{
    uint16_t red[256];
    uint16_t green[256];
    uint16_t blue[256];
    uint8_t pal_pixels[16];
    uint8_t gray4_pixels[8];
    uint32_t raster[16];
    TIFF *tif;
    TIFFOpenOptions *opts;
    size_t i;

    for (i = 0; i < 256; i++)
    {
        red[i] = (uint16_t)(i * 257U);
        green[i] = (uint16_t)((255U - i) * 257U);
        blue[i] = (uint16_t)(((i * 3U) & 0xffU) * 257U);
    }
    for (i = 0; i < sizeof(pal_pixels); i++)
    {
        pal_pixels[i] = (uint8_t)(i * 15U);
    }

    /* Palette image -> exercises colormap copy and makecmap() PALmap */
    tif = TIFFOpen(TEST_FILENAME, "w");
    if (tif == NULL)
    {
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 4);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 4);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_PALETTE);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 4);
    TIFFSetField(tif, TIFFTAG_COLORMAP, red, green, blue);
    if (TIFFWriteEncodedStrip(tif, 0, pal_pixels,
                              (tmsize_t)sizeof(pal_pixels)) !=
        (tmsize_t)sizeof(pal_pixels))
    {
        TIFFClose(tif);
        return 1;
    }
    TIFFClose(tif);

    tif = TIFFOpen(TEST_FILENAME, "r");
    if (tif == NULL)
    {
        return 1;
    }
    if (!TIFFReadRGBAImageOriented(tif, 4, 4, raster, ORIENTATION_TOPLEFT, 0))
    {
        fprintf(stderr, "TIFFReadRGBAImageOriented failed on palette image\n");
        TIFFClose(tif);
        return 1;
    }
    if (TIFFGetR(raster[0]) != 0 || TIFFGetG(raster[0]) != 255)
    {
        fprintf(stderr, "Unexpected palette pixel 0\n");
        TIFFClose(tif);
        return 1;
    }
    TIFFClose(tif);

    /* Tight memory limit must fail cleanly with zero leaks or double-frees. */
    opts = TIFFOpenOptionsAlloc();
    if (opts == NULL)
    {
        return 1;
    }
    TIFFOpenOptionsSetMaxSingleMemAlloc(opts, 400);
    tif = TIFFOpenExt(TEST_FILENAME, "r", opts);
    TIFFOpenOptionsFree(opts);
    if (tif != NULL)
    {
        (void)TIFFReadRGBAImageOriented(tif, 4, 4, raster, ORIENTATION_TOPLEFT,
                                        0);
        TIFFClose(tif);
    }

    /* 4-bit grayscale -> exercises setupMap() and makebwmap() BWmap */
    for (i = 0; i < sizeof(gray4_pixels); i++)
    {
        gray4_pixels[i] = (uint8_t)((i << 4) | (15U - i));
    }
    tif = TIFFOpen(TEST_FILENAME, "w");
    if (tif == NULL)
    {
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 4);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 4);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 4);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 4);
    if (TIFFWriteEncodedStrip(tif, 0, gray4_pixels,
                              (tmsize_t)sizeof(gray4_pixels)) !=
        (tmsize_t)sizeof(gray4_pixels))
    {
        TIFFClose(tif);
        return 1;
    }
    TIFFClose(tif);

    tif = TIFFOpen(TEST_FILENAME, "r");
    if (tif == NULL)
    {
        return 1;
    }
    if (!TIFFReadRGBAImageOriented(tif, 4, 4, raster, ORIENTATION_TOPLEFT, 0))
    {
        fprintf(stderr, "TIFFReadRGBAImageOriented failed on 4-bit gray\n");
        TIFFClose(tif);
        return 1;
    }
    TIFFClose(tif);
    return 0;
}

static int test_logluv_checked_alloc(void)
{
    float pixels[4 * 2 * 3];
    float out[4 * 2 * 3];
    TIFF *tif;
    size_t i;

    if (!TIFFIsCODECConfigured(COMPRESSION_SGILOG))
    {
        return 0;
    }
    for (i = 0; i < 4 * 2 * 3; i++)
    {
        pixels[i] = 0.25f + (float)(i % 5) * 0.1f;
    }

    tif = TIFFOpen(TEST_FILENAME, "w");
    if (tif == NULL)
    {
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 4);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 2);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_SGILOG);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_LOGLUV);
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_FLOAT);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 2);
    if (TIFFWriteEncodedStrip(tif, 0, pixels, (tmsize_t)sizeof(pixels)) !=
        (tmsize_t)sizeof(pixels))
    {
        TIFFClose(tif);
        return 1;
    }
    TIFFClose(tif);

    tif = TIFFOpen(TEST_FILENAME, "r");
    if (tif == NULL)
    {
        return 1;
    }
    TIFFSetField(tif, TIFFTAG_SGILOGDATAFMT, SGILOGDATAFMT_FLOAT);
    if (TIFFReadEncodedStrip(tif, 0, out, (tmsize_t)sizeof(out)) !=
        (tmsize_t)sizeof(out))
    {
        fprintf(stderr, "LogLuv read failed\n");
        TIFFClose(tif);
        return 1;
    }
    TIFFClose(tif);
    return 0;
}

static int test_fax4_and_next_guards(void)
{
    uint8_t fax_src[4 * 2];
    uint8_t fax_out[4 * 2];
    uint8_t next_raw[6];
    uint8_t next_out[2 * 2];
    TIFF *tif;

    if (TIFFIsCODECConfigured(COMPRESSION_CCITTFAX4))
    {
        memset(fax_src, 0x3c, sizeof(fax_src));
        tif = TIFFOpen(TEST_FILENAME, "w");
        if (tif == NULL)
        {
            return 1;
        }
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 16);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 4);
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 1);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISWHITE);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_CCITTFAX4);
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 4);
        if (TIFFWriteEncodedStrip(tif, 0, fax_src, (tmsize_t)sizeof(fax_src)) !=
            (tmsize_t)sizeof(fax_src))
        {
            TIFFClose(tif);
            return 1;
        }
        TIFFClose(tif);

        tif = TIFFOpen(TEST_FILENAME, "r");
        if (tif == NULL)
        {
            return 1;
        }
        /* Fractional-row request must fail cleanly without corrupting state,
         * and a subsequent full-strip read must still succeed. */
        if (TIFFReadEncodedStrip(tif, 0, fax_out, 1) != -1)
        {
            fprintf(stderr, "Fax4 fractional request unexpectedly succeeded\n");
            TIFFClose(tif);
            return 1;
        }
        if (TIFFReadEncodedStrip(tif, 0, fax_out, (tmsize_t)sizeof(fax_out)) !=
            (tmsize_t)sizeof(fax_out))
        {
            fprintf(stderr, "Fax4 full read failed after rejected read\n");
            TIFFClose(tif);
            return 1;
        }
        TIFFClose(tif);
        if (memcmp(fax_src, fax_out, sizeof(fax_src)) != 0)
        {
            fprintf(stderr, "Fax4 decoded output mismatch\n");
            return 1;
        }
    }

    if (TIFFIsCODECConfigured(COMPRESSION_NEXT))
    {
        /* Row 0: LITERALROW (0x00) + 2 literal bytes (0x12, 0x34).
         * Row 1: LITERALROW (0x00) + 2 literal bytes (0x56, 0x78). */
        next_raw[0] = 0x00;
        next_raw[1] = 0x12;
        next_raw[2] = 0x34;
        next_raw[3] = 0x00;
        next_raw[4] = 0x56;
        next_raw[5] = 0x78;

        tif = TIFFOpen(TEST_FILENAME, "w");
        if (tif == NULL)
        {
            return 1;
        }
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 8);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 2);
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 2);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NEXT);
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 2);
        if (TIFFWriteRawStrip(tif, 0, next_raw, (tmsize_t)sizeof(next_raw)) !=
            (tmsize_t)sizeof(next_raw))
        {
            TIFFClose(tif);
            return 1;
        }
        TIFFClose(tif);

        tif = TIFFOpen(TEST_FILENAME, "r");
        if (tif == NULL)
        {
            return 1;
        }
        if (TIFFReadEncodedStrip(tif, 0, next_out,
                                 (tmsize_t)sizeof(next_out)) !=
            (tmsize_t)sizeof(next_out))
        {
            fprintf(stderr, "NeXT valid strip decode failed\n");
            TIFFClose(tif);
            return 1;
        }
        TIFFClose(tif);
        if (next_out[0] != 0x12 || next_out[1] != 0x34 || next_out[2] != 0x56 ||
            next_out[3] != 0x78)
        {
            fprintf(stderr, "NeXT decoded bytes mismatch\n");
            return 1;
        }
    }

    return 0;
}

int main(void)
{
    int status = 0;

    if (test_configured_codecs() != 0)
    {
        status = 1;
    }
    if (test_predictor_horizontal_encode_decode() != 0)
    {
        status = 1;
    }
    if (test_getimage_and_alloc_limits() != 0)
    {
        status = 1;
    }
    if (test_logluv_checked_alloc() != 0)
    {
        status = 1;
    }
    if (test_fax4_and_next_guards() != 0)
    {
        status = 1;
    }

    unlink(TEST_FILENAME);
    return status;
}
