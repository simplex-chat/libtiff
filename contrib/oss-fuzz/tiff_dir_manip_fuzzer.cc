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

/* Custom tags merged into the main directory (public obsolete
 * TIFFFieldInfo; FIELD_CUSTOM and TIFF_VARIABLE are exported by tiffio.h).
 * Tag numbers 65001..65006 are outside every standard range. */
const uint32_t kTagAscii = 65001;
const uint32_t kTagBytes = 65002;
const uint32_t kTagShorts = 65003;
const uint32_t kTagLongs = 65004;
const uint32_t kTagRational = 65005;
const uint32_t kTagDoubles = 65006;

const TIFFFieldInfo kCustomFields[] = {
    {kTagAscii, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_ASCII, FIELD_CUSTOM, 1, 0,
     "FuzzAscii"},
    {kTagBytes, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_BYTE, FIELD_CUSTOM, 1, 1,
     "FuzzBytes"},
    {kTagShorts, 3, 3, TIFF_SHORT, FIELD_CUSTOM, 1, 0, "FuzzShorts"},
    {kTagLongs, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_LONG, FIELD_CUSTOM, 1, 1,
     "FuzzLongs"},
    {kTagRational, 1, 1, TIFF_RATIONAL, FIELD_CUSTOM, 1, 0, "FuzzRational"},
    {kTagDoubles, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_DOUBLE, FIELD_CUSTOM, 1, 1,
     "FuzzDoubles"},
};
const uint32_t kNumCustomFields =
    sizeof(kCustomFields) / sizeof(kCustomFields[0]);

/* Standard EXIF tag numbers (public EXIF specification values; the
 * EXIFTAG_* macros themselves are internal to libtiff). */
const uint32_t kExifTagExposureTime = 33434; /* RATIONAL */
const uint32_t kExifTagFNumber = 33437;      /* RATIONAL */
const uint32_t kExifTagISOSpeed = 34855;     /* SHORT */
/* Standard TIFF tag numbers for IFD pointers. */
const uint32_t kTiffTagExifIFD = 34665;

const uint32_t kMaxOps = 24;
const uint32_t kMaxCustomCount = 16;
const uint32_t kMaxAsciiLen = 63;
const uint32_t kMaxDirsWalk = 4;

} /* namespace */

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    TIFFSetErrorHandler(handle_error);
    TIFFSetWarningHandler(handle_error);

    if (size < 4)
    {
        return 0;
    }
    FuzzedDataProvider fdp(data, size);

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

    /* Merge the custom fields into this handle's main directory. */
    TIFFMergeFieldInfo(tif, kCustomFields, kNumCustomFields);

    /* Base image: 8x8 8-bit gray, one uncompressed strip. */
    uint16_t bpsv[1] = {8};
    uint8_t strip[8 * 8];
    for (size_t i = 0; i < sizeof(strip); i++)
    {
        strip[i] = static_cast<uint8_t>(i * 31 + 7);
    }
    bool ok =
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 8) &&
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 8) &&
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1) &&
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bpsv) &&
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK) &&
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) &&
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 8) &&
        TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE) &&
        TIFFWriteEncodedStrip(tif, 0, strip, sizeof(strip)) == sizeof(strip) &&
        TIFFWriteDirectory(tif);
    if (!ok)
    {
        TIFFClose(tif);
        TIFFMemoryBufferFree(&mem);
        return 0;
    }

    for (uint32_t op = 0; op < kMaxOps && fdp.remaining_bytes() >= 2; op++)
    {
        const uint8_t sel = fdp.ConsumeIntegral<uint8_t>();
        const uint8_t sub = fdp.ConsumeIntegral<uint8_t>();
        switch (sel % 16)
        {
            case 0: /* custom ASCII */
            {
                std::string s = fdp.ConsumeRandomLengthString(kMaxAsciiLen);
                if (!s.empty())
                {
                    TIFFSetField(tif, kTagAscii, s.c_str());
                }
                break;
            }
            case 1: /* custom BYTE array (count + pointer) */
            {
                std::vector<uint8_t> v = fdp.ConsumeBytes<uint8_t>(
                    fdp.ConsumeIntegralInRange<uint8_t>(
                        1, static_cast<uint8_t>(kMaxCustomCount)));
                if (!v.empty())
                {
                    TIFFSetField(tif, kTagBytes,
                                 static_cast<uint32_t>(v.size()), v.data());
                }
                break;
            }
            case 2: /* custom SHORT array, fixed count 3 */
            {
                uint16_t s3[3];
                for (int i = 0; i < 3; i++)
                {
                    s3[i] = fdp.ConsumeIntegral<uint16_t>();
                }
                TIFFSetField(tif, kTagShorts, s3);
                break;
            }
            case 3: /* custom LONG array (count + pointer) */
            {
                std::vector<uint32_t> v;
                for (uint8_t i = 0;
                     i < fdp.ConsumeIntegralInRange<uint8_t>(
                             1, static_cast<uint8_t>(kMaxCustomCount));
                     i++)
                {
                    v.push_back(fdp.ConsumeIntegral<uint32_t>());
                }
                if (!v.empty())
                {
                    TIFFSetField(tif, kTagLongs,
                                 static_cast<uint32_t>(v.size()), v.data());
                }
                break;
            }
            case 4: /* custom RATIONAL (single value) */
            {
                double d = fdp.ConsumeFloatingPoint<double>();
                TIFFSetField(tif, kTagRational, d);
                break;
            }
            case 5: /* custom DOUBLE array (count + pointer) */
            {
                std::vector<double> v;
                for (uint8_t i = 0;
                     i < fdp.ConsumeIntegralInRange<uint8_t>(
                             1, static_cast<uint8_t>(kMaxCustomCount));
                     i++)
                {
                    v.push_back(fdp.ConsumeFloatingPoint<double>());
                }
                if (!v.empty())
                {
                    TIFFSetField(tif, kTagDoubles,
                                 static_cast<uint32_t>(v.size()), v.data());
                }
                break;
            }

            case 6: /* read all custom fields back with matching types */
            {
                char *ascii = nullptr;
                uint32_t bcount = 0;
                uint8_t *bptr = nullptr;
                uint16_t *s3 = nullptr;
                uint32_t lcount = 0;
                uint32_t *lptr = nullptr;
                float rat = 0.0f;
                uint32_t dcount = 0;
                double *dptr = nullptr;
                TIFFGetField(tif, kTagAscii, &ascii);
                TIFFGetField(tif, kTagBytes, &bcount, &bptr);
                TIFFGetField(tif, kTagShorts, &s3);
                TIFFGetField(tif, kTagLongs, &lcount, &lptr);
                TIFFGetField(tif, kTagRational, &rat);
                TIFFGetField(tif, kTagDoubles, &dcount, &dptr);
                break;
            }
            case 7: /* a standard tag, chosen by sub */
            {
                switch (sub % 6)
                {
                    case 0:
                    {
                        std::string s =
                            fdp.ConsumeRandomLengthString(kMaxAsciiLen);
                        if (!s.empty())
                        {
                            TIFFSetField(tif, TIFFTAG_DOCUMENTNAME, s.c_str());
                        }
                        break;
                    }
                    case 1:
                        TIFFSetField(tif, TIFFTAG_ORIENTATION,
                                     static_cast<uint16_t>(1 + (sub >> 5)));
                        break;
                    case 2:
                        TIFFSetField(tif, TIFFTAG_XRESOLUTION,
                                     fdp.ConsumeFloatingPoint<float>());
                        break;
                    case 3:
                    {
                        uint16_t pg[2] = {fdp.ConsumeIntegral<uint16_t>(),
                                          fdp.ConsumeIntegral<uint16_t>()};
                        TIFFSetField(tif, TIFFTAG_PAGENUMBER, pg[0], pg[1]);
                        break;
                    }
                    case 4:
                        TIFFSetField(tif, TIFFTAG_IMAGEDEPTH,
                                     fdp.ConsumeIntegral<uint32_t>());
                        break;
                    default:
                    {
                        std::vector<uint8_t> v = fdp.ConsumeBytes<uint8_t>(
                            fdp.ConsumeIntegralInRange<uint8_t>(
                                1, static_cast<uint8_t>(kMaxCustomCount)));
                        if (!v.empty())
                        {
                            TIFFSetField(tif, TIFFTAG_XMLPACKET,
                                         static_cast<uint32_t>(v.size()),
                                         v.data());
                        }
                        break;
                    }
                }
                break;
            }
            case 8: /* finish the current directory, start a new one */
                TIFFWriteDirectory(tif);
                break;
            case 9: /* checkpoint the current directory to the file */
                TIFFCheckpointDirectory(tif);
                break;
            case 10: /* reload a written directory, then rewrite it */
            {
                tdir_t nd = TIFFNumberOfDirectories(tif);
                if (nd > 0 && TIFFSetDirectory(tif, sub % nd))
                {
                    std::string s = fdp.ConsumeRandomLengthString(31);
                    if (!s.empty())
                    {
                        TIFFSetField(tif, kTagAscii, s.c_str());
                    }
                    TIFFRewriteDirectory(tif);
                }
                break;
            }

            case 11: /* jump between written directories */
            {
                tdir_t nd = TIFFNumberOfDirectories(tif);
                if (nd > 0)
                {
                    TIFFSetDirectory(tif, sub % nd);
                }
                break;
            }
            case 12: /* unlink a written directory (1-based numbering) */
            {
                tdir_t nd = TIFFNumberOfDirectories(tif);
                if (nd >= 2)
                {
                    TIFFUnlinkDirectory(tif, 1 + (sub % nd));
                }
                break;
            }
            case 13: /* flush accumulated state to the backing stream */
                TIFFFlush(tif);
                break;
            case 14: /* EXIF custom directory + pointer from main dir */
            {
                uint64_t dir_offset = 0;
                if (TIFFCreateEXIFDirectory(tif) == 0)
                {
                    TIFFSetField(tif, kExifTagExposureTime,
                                 fdp.ConsumeFloatingPoint<double>());
                    TIFFSetField(tif, kExifTagFNumber,
                                 fdp.ConsumeFloatingPoint<double>());
                    /* EXIFTAG_ISOSPEEDRATINGS is C16_UINT16 (count +
                     * pointer): pass count and array, never a scalar. */
                    uint16_t iso = fdp.ConsumeIntegral<uint16_t>();
                    TIFFSetField(tif, kExifTagISOSpeed,
                                 static_cast<uint16_t>(1), &iso);
                    if (TIFFWriteCustomDirectory(tif, &dir_offset) &&
                        TIFFSetDirectory(tif, 0))
                    {
                        TIFFSetField(tif, kTiffTagExifIFD, dir_offset);
                    }
                }
                break;
            }
            case 15: /* walk what has been written so far, then stop */
            {
                TIFFClose(tif);
                TIFF *rt = TIFFMemoryBufferOpenRead(&mem);
                if (rt != nullptr)
                {
                    tdir_t nd = TIFFNumberOfDirectories(rt);
                    tdir_t maxd = nd < kMaxDirsWalk ? nd : kMaxDirsWalk;
                    for (tdir_t d = 0; d < maxd; d++)
                    {
                        if (!TIFFSetDirectory(rt, d))
                        {
                            break;
                        }
                        uint32_t w = 0;
                        char *ascii = nullptr;
                        uint32_t bcount = 0;
                        uint8_t *bptr = nullptr;
                        uint64_t exif_ifd = 0;
                        TIFFGetField(rt, TIFFTAG_IMAGEWIDTH, &w);
                        TIFFGetField(rt, kTagBytes, &bcount, &bptr);
                        TIFFGetField(rt, kTagAscii, &ascii);
                        TIFFGetField(rt, kTiffTagExifIFD, &exif_ifd);
                    }
                    TIFFClose(rt);
                }
                TIFFMemoryBufferFree(&mem);
                return 0;
            }
        }
    }

    TIFFClose(tif);
    TIFFMemoryBufferFree(&mem);
    return 0;
}
