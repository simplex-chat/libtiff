/* Copyright (c) 2026 The libtiff contributors
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software, and (ii) the names of the copyright holders
 * may not be used in advertising or publicity relating to distribution of
 * the software without specific, written prior permission.
 *
 * THE SOFTWARE IS PROVIDED AS-IS AND WITHOUT WARRANTY OF ANY KIND, EXPRESS,
 * IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY WARRANTY OF
 * MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 */

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <fuzzer/FuzzedDataProvider.h>
#include <tiffio.h>

#include "tiff_memory_reader.h"

extern "C" void handle_error(const char *, const char *, va_list) { return; }

namespace
{

struct CodecRow
{
    uint16_t compression;
    uint16_t bps;
    uint16_t spp;
    uint16_t photometric;
    uint16_t planar;
    uint16_t sampleformat;
    uint16_t predictor;     /* default predictor */
    uint16_t alt_predictor; /* 0 = no alternative */
    bool lossless;          /* decode(encode(x)) must be exact */
};

const CodecRow kCodecs[] = {
    /* COMPRESSION_NONE */
    {COMPRESSION_NONE, 8, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    {COMPRESSION_NONE, 8, 3, PHOTOMETRIC_RGB, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    {COMPRESSION_NONE, 16, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    {COMPRESSION_NONE, 8, 3, PHOTOMETRIC_RGB, PLANARCONFIG_SEPARATE,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    {COMPRESSION_NONE, 32, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_IEEEFP, PREDICTOR_NONE, 0, true},
    /* PACKBITS */
    {COMPRESSION_PACKBITS, 8, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    {COMPRESSION_PACKBITS, 4, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    {COMPRESSION_PACKBITS, 8, 3, PHOTOMETRIC_RGB, PLANARCONFIG_SEPARATE,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    /* LZW with and without horizontal predictor */
    {COMPRESSION_LZW, 8, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, PREDICTOR_HORIZONTAL, true},
    {COMPRESSION_LZW, 8, 3, PHOTOMETRIC_RGB, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_HORIZONTAL, PREDICTOR_NONE, true},
    {COMPRESSION_LZW, 16, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_HORIZONTAL, 0, true},
    {COMPRESSION_LZW, 8, 3, PHOTOMETRIC_RGB, PLANARCONFIG_SEPARATE,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    /* DEFLATE / Adobe DEFLATE, incl. floating-point predictors */
    {COMPRESSION_DEFLATE, 8, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, PREDICTOR_HORIZONTAL, true},
    {COMPRESSION_DEFLATE, 8, 3, PHOTOMETRIC_RGB, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_HORIZONTAL, 0, true},
    {COMPRESSION_DEFLATE, 32, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_IEEEFP, PREDICTOR_FLOATINGPOINT, 0, true},
    {COMPRESSION_ADOBE_DEFLATE, 16, 1, PHOTOMETRIC_MINISBLACK,
     PLANARCONFIG_CONTIG, SAMPLEFORMAT_UINT, PREDICTOR_HORIZONTAL, 0, true},
    /* ZSTD (compiled in only when libzstd is present; skipped otherwise) */
    {COMPRESSION_ZSTD, 8, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, PREDICTOR_HORIZONTAL, true},
    {COMPRESSION_ZSTD, 16, 3, PHOTOMETRIC_RGB, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    {COMPRESSION_ZSTD, 32, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_IEEEFP, PREDICTOR_FLOATINGPOINT, 0, true},
    /* LERC (compiled in only when liblerc is present; skipped otherwise) */
    {COMPRESSION_LERC, 8, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    {COMPRESSION_LERC, 8, 3, PHOTOMETRIC_RGB, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    {COMPRESSION_LERC, 32, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_IEEEFP, PREDICTOR_NONE, 0, true},
    /* JPEG */
    {COMPRESSION_JPEG, 8, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, false},
    {COMPRESSION_JPEG, 8, 3, PHOTOMETRIC_YCBCR, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, false},
    {COMPRESSION_JPEG, 8, 3, PHOTOMETRIC_RGB, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, false},
    {COMPRESSION_JPEG, 8, 4, PHOTOMETRIC_SEPARATED, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, false},
    {COMPRESSION_JPEG, 8, 3, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_SEPARATE,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, false},
    /* PixarLog (lossy quantisation) */
    {COMPRESSION_PIXARLOG, 8, 1, PHOTOMETRIC_MINISBLACK, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, false},
    {COMPRESSION_PIXARLOG, 8, 3, PHOTOMETRIC_RGB, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, false},
    /* SGILOG / SGILOG24 (LogLuv family, tone-mapped) */
    {COMPRESSION_SGILOG, 16, 1, PHOTOMETRIC_LOGL, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_INT, PREDICTOR_NONE, 0, false},
    {COMPRESSION_SGILOG, 16, 3, PHOTOMETRIC_LOGLUV, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_INT, PREDICTOR_NONE, 0, false},
    {COMPRESSION_SGILOG24, 8, 3, PHOTOMETRIC_LOGLUV, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_IEEEFP, PREDICTOR_NONE, 0, false},
    /* CCITT Group 3 / Group 4 (bps 1, pad-free widths enforced) */
    {COMPRESSION_CCITTFAX3, 1, 1, PHOTOMETRIC_MINISWHITE, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    {COMPRESSION_CCITTFAX4, 1, 1, PHOTOMETRIC_MINISWHITE, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    {COMPRESSION_CCITTFAX3, 1, 3, PHOTOMETRIC_MINISWHITE, PLANARCONFIG_SEPARATE,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    {COMPRESSION_CCITTFAX4, 1, 3, PHOTOMETRIC_MINISWHITE, PLANARCONFIG_SEPARATE,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    /* ThunderScan (bps 4, pad-free widths enforced) */
    {COMPRESSION_THUNDERSCAN, 4, 1, PHOTOMETRIC_MINISWHITE, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true},
    /* WebP (compiled in only when libwebp is present; skipped otherwise) */
    {COMPRESSION_WEBP, 8, 3, PHOTOMETRIC_RGB, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, false},
    {COMPRESSION_WEBP, 8, 4, PHOTOMETRIC_RGB, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, false},
    {COMPRESSION_WEBP, 8, 3, PHOTOMETRIC_RGB, PLANARCONFIG_CONTIG,
     SAMPLEFORMAT_UINT, PREDICTOR_NONE, 0, true}, /* lossless variant */
};
const size_t kNumCodecs = sizeof(kCodecs) / sizeof(kCodecs[0]);

const uint32_t kMaxDim = 64;
const uint32_t kMaxChunks = 4; /* strips/tiles encoded per input */

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    TIFFSetErrorHandler(handle_error);
    TIFFSetWarningHandler(handle_error);

    if (size < 6)
    {
        return 0;
    }
    FuzzedDataProvider fdp(data, size);
    const uint8_t b[6] = {
        fdp.ConsumeIntegral<uint8_t>(), fdp.ConsumeIntegral<uint8_t>(),
        fdp.ConsumeIntegral<uint8_t>(), fdp.ConsumeIntegral<uint8_t>(),
        fdp.ConsumeIntegral<uint8_t>(), fdp.ConsumeIntegral<uint8_t>()};

    const CodecRow &row = kCodecs[b[0] % kNumCodecs];

    /* Geometry: pad-free widths for sub-byte sample rows so the lossless
     * round trip has no implementation-defined pad-bit freedom. */
    uint32_t width = 1 + (b[1] & (kMaxDim - 1));
    if (row.bps == 1)
    {
        width = (width + 7u) & ~7u;
    }
    else if (row.bps == 4)
    {
        width = (width + 1u) & ~1u;
    }
    const uint32_t height = 1 + (b[2] & (kMaxDim - 1));
    const bool tiled = (b[4] & 0x01) != 0;
    const uint32_t rows_per_strip = 1 + (b[3] % height);
    const uint32_t tile_dim = 16u * (1u + ((b[3] >> 2) & 3u));
    const uint32_t n_write = 1u + ((b[4] >> 1) & 3u);
    const bool use_alt_pred = (row.alt_predictor != 0) && ((b[4] & 0x08) != 0);
    const uint16_t quality = static_cast<uint16_t>(5 + ((b[4] >> 4) & 31) * 3);
    const uint8_t mode = b[5] & 0x03;
    const uint16_t orientation = static_cast<uint16_t>(1 + ((b[5] >> 2) & 7));
    const bool flip_fillorder = (b[5] & 0x40) != 0;

    TIFFMemoryBuffer mem;
    if (!TIFFMemoryBufferInit(&mem))
    {
        return 0;
    }
    TIFF *tif = TIFFMemoryBufferOpenWrite(&mem);
    if (tif == nullptr)
    {
        TIFFMemoryBufferFree(&mem);
        return 0;
    }

    uint16_t bpsv[4] = {row.bps, row.bps, row.bps, row.bps};
    uint16_t predictor = use_alt_pred ? row.alt_predictor : row.predictor;
    bool ok = TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width) &&
              TIFFSetField(tif, TIFFTAG_IMAGELENGTH, height) &&
              TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, row.spp) &&
              TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bpsv) &&
              TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, row.photometric) &&
              TIFFSetField(tif, TIFFTAG_PLANARCONFIG, row.planar) &&
              TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, row.sampleformat) &&
              TIFFSetField(tif, TIFFTAG_COMPRESSION, row.compression);
    if (!ok)
    {
        /* Codec not compiled in (WebP/ZSTD/LERC) or rejected config:
         * legitimate, skip this input. */
        TIFFClose(tif);
        TIFFMemoryBufferFree(&mem);
        return 0;
    }
    if (ok)
    {
        ok = tiled
                 ? TIFFSetField(tif, TIFFTAG_TILEWIDTH, tile_dim) != 0 &&
                       TIFFSetField(tif, TIFFTAG_TILELENGTH, tile_dim) != 0
                 : TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rows_per_strip) != 0;
    }
    if (ok && predictor != PREDICTOR_NONE)
    {
        ok = TIFFSetField(tif, TIFFTAG_PREDICTOR, predictor) != 0;
    }
    if (ok && row.bps < 8)
    {
        ok = TIFFSetField(tif, TIFFTAG_FILLORDER,
                          flip_fillorder ? FILLORDER_LSB2MSB
                                         : FILLORDER_MSB2LSB) != 0;
    }
    if (ok)
    {
        ok = TIFFSetField(tif, TIFFTAG_ORIENTATION, orientation) != 0;
    }
    if (ok && row.compression == COMPRESSION_JPEG)
    {
        ok = TIFFSetField(tif, TIFFTAG_JPEGQUALITY, quality) != 0;
        if (ok && row.photometric == PHOTOMETRIC_YCBCR && use_alt_pred)
        {
            ok = TIFFSetField(tif, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB) !=
                 0;
        }
    }
    if (ok && row.compression == COMPRESSION_WEBP)
    {
        ok = TIFFSetField(tif, TIFFTAG_WEBP_LEVEL, quality) != 0;
        if (ok && row.lossless)
        {
            ok = TIFFSetField(tif, TIFFTAG_WEBP_LOSSLESS, 1) != 0;
        }
        if (ok && row.spp == 4)
        {
            uint16_t extra = EXTRASAMPLE_UNASSALPHA;
            ok = TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 1, &extra) != 0;
        }
    }
    if (!ok)
    {
        TIFFClose(tif);
        TIFFMemoryBufferFree(&mem);
        return 0;
    }

    /* Encode up to kMaxChunks strips/tiles from the fuzz payload, padding
     * deterministically so payload mutations map to stable encoder input. */
    std::vector<uint8_t> payload = fdp.ConsumeRemainingBytes<uint8_t>();
    size_t payload_pos = 0;
    std::vector<std::vector<uint8_t>> expected(kMaxChunks);

    tmsize_t chunk_size = tiled ? TIFFTileSize(tif) : TIFFStripSize(tif);
    if (chunk_size <= 0 ||
        static_cast<uint64_t>(chunk_size) > TIFF_FUZZ_MAX_ALLOC)
    {
        TIFFClose(tif);
        TIFFMemoryBufferFree(&mem);
        return 0;
    }
    uint32_t n_chunks =
        tiled ? TIFFNumberOfTiles(tif) : TIFFNumberOfStrips(tif);
    if (n_chunks > kMaxChunks)
    {
        n_chunks = kMaxChunks;
    }
    if (n_chunks > n_write)
    {
        n_chunks = n_write;
    }
    for (uint32_t i = 0; i < n_chunks; i++)
    {
        std::vector<uint8_t> &buf = expected[i];
        size_t take = payload.size() - payload_pos;
        if (take > static_cast<size_t>(chunk_size))
        {
            take = static_cast<size_t>(chunk_size);
        }
        buf.assign(payload.begin() + payload_pos,
                   payload.begin() + payload_pos + take);
        payload_pos += take;
        while (buf.size() < static_cast<size_t>(chunk_size))
        {
            buf.push_back(
                static_cast<uint8_t>((i * 97 + buf.size() * 13) ^ 0x5A));
        }
        tmsize_t got =
            tiled ? TIFFWriteEncodedTile(tif, i, buf.data(), chunk_size)
                  : TIFFWriteEncodedStrip(tif, i, buf.data(), chunk_size);
        if (got != chunk_size)
        {
            break;
        }
    }

    /* Directory modes: 0 plain close; 1 checkpoint; 2 second directory;
     * 3 checkpoint + reload + rewrite (exercises tif_dirwrite rewriting). */
    if (mode == 1 || mode == 3)
    {
        TIFFCheckpointDirectory(tif);
    }
    else if (mode == 2)
    {
        if (TIFFWriteDirectory(tif))
        {
            uint32_t w2 = 1 + (width % 16);
            uint32_t h2 = 1 + (height % 16);
            TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, w2);
            TIFFSetField(tif, TIFFTAG_IMAGELENGTH, h2);
            if (!tiled)
            {
                TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, h2);
            }
            TIFFWriteDirectory(tif);
        }
    }
    if ((mode == 1 || mode == 3) && !payload.empty())
    {
        /* ASCII ImageDescription derived from the payload (bounded). */
        size_t dlen = payload.size() < 200 ? payload.size() : 200;
        std::vector<char> desc(payload.begin(), payload.begin() + dlen);
        if (desc[dlen - 1] == '\0')
        {
            desc[dlen - 1] = '.';
        }
        desc.push_back('\0');
        TIFFSetField(tif, TIFFTAG_IMAGEDESCRIPTION, desc.data());
    }
    if (mode == 3)
    {
        if (TIFFSetDirectory(tif, 0))
        {
            TIFFRewriteDirectory(tif);
        }
    }
    TIFFClose(tif);

    TIFFMemoryBufferFree(&mem);
    return 0;
}
