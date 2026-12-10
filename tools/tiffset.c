/******************************************************************************
 * Project:  libtiff tools
 * Purpose:  Mainline for setting metadata in existing TIFF files.
 * Author:   Frank Warmerdam, warmerdam@pobox.com
 *
 ******************************************************************************
 * Copyright (c) 2000, Frank Warmerdam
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
 ******************************************************************************
 */

#include "tif_config.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tiff_tools.h"
#include "tiffio.h"
#include "tiffiop.h"

#ifdef NEED_LIBPORT
#include "libport.h"
#endif

#ifndef EXIT_SUCCESS
#define EXIT_SUCCESS 0
#endif
#ifndef EXIT_FAILURE
#define EXIT_FAILURE 1
#endif

/*
  Visual Studio does not support _fseeki64 and _ftelli64 until the 2005 release.
  Without these interfaces, files over 2GB in size are not supported for
  Windows.
  For MinGW, __MSVCRT_VERSION__ must be at least 0x800 to expose these
  interfaces. The MinGW compiler must support the requested version.  MinGW
  does not distribute the CRT (it is supplied by Microsoft) so the correct CRT
  must be available on the target computer in order for the program to run.
*/
#if defined(_WIN32) && !(defined(_MSC_VER) && _MSC_VER < 1400) &&              \
    !(defined(__MSVCRT_VERSION__) && __MSVCRT_VERSION__ < 0x800)
#define TIFFfseek(stream, offset, whence)                                      \
    _fseeki64(stream, /* __int64 */ offset, whence)
#define TIFFftell(stream) /* __int64 */ _ftelli64(stream)
#pragma message("...... _fseeki64 defined ....")
#else
#define TIFFfseek(stream, offset, whence) fseek(stream, offset, whence)
#define TIFFftell(stream) ftell(stream)
#endif

#define DEFAULT_MAX_MALLOC (256 * 1024 * 1024)

/* malloc size limit (in bytes)
 * disabled when set to 0 */
static tmsize_t maxMalloc = DEFAULT_MAX_MALLOC;

static const char usageMsg[] =
    "Set the value of a TIFF header to a specified value\n\n"
    "usage: tiffset [options] filename\n"
    "where options are:\n"
    " -s  <tagname> [count] <value>...   set the tag value\n"
    " -u  <tagname> to unset the tag\n"
    " -d  <dirno> set the directory\n"
    " -sd <diroff> set the subdirectory\n"
    " -sf <tagname> <filename>  read the tag value from file (for ASCII tags "
    "only)\n"
    " -m  <size>  set maximum memory allocation size (MiB). 0 to disable "
    "limit. Must be first parameter.\n"
    " -h  this help screen\n"
    " The options can be repeated and are processed sequentially.\n";

static int IsHelpOption(const char *arg)
{
    return strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0;
}

static void usage(int code) TIFF_ATTRIBUTE((__noreturn__));

static void usage(int code)
{
    FILE *out = (code == EXIT_SUCCESS) ? stdout : stderr;

    fprintf(out, "%s\n\n", TIFFGetVersion());
    fprintf(out, "%s", usageMsg);
    exit(code);
}

/*
 * Whether TIFFSetField() takes a single integer value for @p fip, although
 * its count in the file varies.  libtiff stores one value for all of the
 * samples of SampleFormat, MinSampleValue, MaxSampleValue and DataType.
 */
static int IsSingleValueField(const TIFFField *fip)
{
    const TIFFSetGetFieldType type = fip->set_get_field_type;
    if (TIFFFieldWriteCount(fip) != TIFF_VARIABLE || TIFFFieldPassCount(fip) ||
        TIFFFieldDataType(fip) == TIFF_ANY)
    {
        return 0;
    }
    return type == TIFF_SETGET_UINT8 || type == TIFF_SETGET_SINT8 ||
           type == TIFF_SETGET_UINT16 || type == TIFF_SETGET_SINT16 ||
           type == TIFF_SETGET_UINT32 || type == TIFF_SETGET_SINT32 ||
           type == TIFF_SETGET_UINT64 || type == TIFF_SETGET_SINT64;
}

/* Whether the @p count integer values are all the same (and there is one). */
static int AllValuesEqual(char *const *values, int count)
{
    int i;
    if (count < 1)
    {
        return 0;
    }
    for (i = 1; i < count; i++)
    {
        if (strtoll(values[i], NULL, 10) != strtoll(values[0], NULL, 10))
        {
            return 0;
        }
    }
    return 1;
}

static const TIFFField *GetField(TIFF *tiff, const char *tagname)
{
    const TIFFField *fip;

    if (atoi(tagname) > 0)
    {
        fip = TIFFFieldWithTag(tiff, (ttag_t)atoi(tagname));
    }
    else
    {
        fip = TIFFFieldWithName(tiff, tagname);
    }

    if (!fip)
    {
        fprintf(stderr, "Field name \"%s\" is not recognised.\n", tagname);
        return (TIFFField *)NULL;
    }

    return fip;
}

/**
 * This custom malloc function enforce a maximum allocation size
 */
static void *limitMalloc(tmsize_t s)
{
    if (s < 0 || (maxMalloc && (s > maxMalloc)))
    {
        fprintf(stderr,
                "MemoryLimitError: allocation of %" TIFF_SSIZE_FORMAT
                " bytes is forbidden. Limit is %" TIFF_SSIZE_FORMAT ".\n",
                s, maxMalloc);
        fprintf(stderr, "                  use -m option to change limit.\n");
        return NULL;
    }
    return _TIFFmalloc(s);
}

int main(int argc, char *argv[])
{
    /* On an error, tiffset exits without closing the file, as closing
     * would write out the changes made so far.  Static, so that the
     * abandoned handle is still reachable at exit and is not reported as
     * a leak. */
    static TIFF *tiff;
    int arg_index;

    if (argc < 2)
    {
        usage(EXIT_FAILURE);
    }
    /* The last argument is the file, which is opened before the options
     * are processed; so look for a help request, or an option given
     * without a file, first. */
    if (IsHelpOption(argv[1]) || IsHelpOption(argv[argc - 1]))
    {
        usage(EXIT_SUCCESS);
    }
    if (argc == 2 && argv[1][0] == '-' && argv[1][1] != '\0')
    {
        fprintf(stderr, "Missing file name after %s.\n", argv[1]);
        usage(EXIT_FAILURE);
    }

    tiff = TIFFOpen(argv[argc - 1], "r+");
    if (tiff == NULL)
    {
        return EXIT_FAILURE;
    }

    for (arg_index = 1; arg_index < argc - 1; arg_index++)
    {
        if (strcmp(argv[arg_index], "-d") == 0 && arg_index < argc - 2)
        {
            arg_index++;
            if (TIFFSetDirectory(tiff, (tdir_t)atoi(argv[arg_index])) != 1)
            {
                fprintf(stderr, "Failed to set directory=%s\n",
                        argv[arg_index]);
                return EXIT_FAILURE;
            }
            arg_index++;
        }
        if (strcmp(argv[arg_index], "-sd") == 0 && arg_index < argc - 2)
        {
            arg_index++;
            if (TIFFSetSubDirectory(tiff, (uint64_t)atoi(argv[arg_index])) != 1)
            {
                fprintf(stderr, "Failed to set sub directory=%s\n",
                        argv[arg_index]);
                return EXIT_FAILURE;
            }
            arg_index++;
        }
        /* Add unset option to tiffset -- Zach Baker (niquil@niquil.net)
         * 11/14/2012 */
        if (strcmp(argv[arg_index], "-u") == 0 && arg_index < argc - 2)
        {
            const TIFFField *fip;
            const char *tagname;
            arg_index++;
            tagname = argv[arg_index];
            fip = GetField(tiff, tagname);
            if (!fip)
            {
                return EXIT_FAILURE;
            }

            if (TIFFUnsetField(tiff, TIFFFieldTag(fip)) != 1)
            {
                fprintf(stderr, "Failed to unset %s\n", TIFFFieldName(fip));
                return EXIT_FAILURE;
            }
            arg_index++;
        }
        else if (strcmp(argv[arg_index], "-s") == 0 && arg_index < argc - 3)
        {
            const TIFFField *fip;
            const char *tagname;

            arg_index++;
            tagname = argv[arg_index];
            fip = GetField(tiff, tagname);

            if (!fip)
            {
                return EXIT_FAILURE;
            }

            arg_index++;
            if (TIFFFieldDataType(fip) == TIFF_ASCII)
            {
                if (TIFFFieldPassCount(fip))
                {
                    size_t len;
                    len = strlen(argv[arg_index]) + 1;
                    if (len > UINT16_MAX ||
                        TIFFSetField(tiff, TIFFFieldTag(fip), (uint16_t)len,
                                     argv[arg_index]) != 1)
                    {
                        fprintf(stderr, "Failed to set %s=%s\n",
                                TIFFFieldName(fip), argv[arg_index]);
                        return EXIT_FAILURE;
                    }
                }
                else
                {
                    if (TIFFSetField(tiff, TIFFFieldTag(fip),
                                     argv[arg_index]) != 1)
                    {
                        fprintf(stderr, "Failed to set %s=%s\n",
                                TIFFFieldName(fip), argv[arg_index]);
                        return EXIT_FAILURE;
                    }
                }
            }
            else if (TIFFFieldWriteCount(fip) > 0 ||
                     TIFFFieldWriteCount(fip) == TIFF_VARIABLE)
            {
                int ret = 1;
                short wc;
                const int single = IsSingleValueField(fip);

                if (TIFFFieldWriteCount(fip) == TIFF_VARIABLE)
                {
                    wc = (short)atoi(argv[arg_index++]);
                }
                else
                {
                    wc = (short)TIFFFieldWriteCount(fip);
                }

                if (wc < 0)
                {
                    fprintf(stderr, "Invalid count %d for %s tag\n", wc,
                            TIFFFieldName(fip));
                    return EXIT_FAILURE;
                }
                if (argc - arg_index < wc)
                {
                    fprintf(stderr,
                            "Number of tag values is not enough. "
                            "Expected %d values for %s tag, got %d\n",
                            wc, TIFFFieldName(fip), argc - arg_index);
                    return EXIT_FAILURE;
                }

                if (single && !AllValuesEqual(argv + arg_index, wc))
                {
                    fprintf(stderr,
                            "%s takes one value, the same for every sample\n",
                            TIFFFieldName(fip));
                    ret = 0;
                }
                else if (!single &&
                         (wc > 1 || TIFFFieldWriteCount(fip) == TIFF_VARIABLE))
                {
                    int i, size;
                    void *array;

                    switch (TIFFFieldDataType(fip))
                    {
                        /*
                         * XXX: We can't use TIFFDataWidth()
                         * to determine the space needed to store
                         * the value. For TIFF_RATIONAL values
                         * TIFFDataWidth() returns 8, but we use 4-byte
                         * float to represent rationals.
                         */
                        case TIFF_BYTE:
                        case TIFF_ASCII:
                        case TIFF_SBYTE:
                        case TIFF_UNDEFINED:
                            size = 1;
                            break;

                        case TIFF_SHORT:
                        case TIFF_SSHORT:
                            size = 2;
                            break;

                        case TIFF_LONG:
                        case TIFF_SLONG:
                        case TIFF_FLOAT:
                        case TIFF_RATIONAL:
                        case TIFF_SRATIONAL:
                            size = 4;
                            break;

                        case TIFF_IFD:
                            /* Stored as 64-bit values, like IFD8, when the
                             * field has the IFD8 set/get type, which
                             * TIFFMergeFieldInfo() and unknown tags give. */
                            size = TIFFFieldSetGetSize(fip) == 8 ? 8 : 4;
                            break;

                        case TIFF_LONG8:
                        case TIFF_SLONG8:
                        case TIFF_IFD8:
                        case TIFF_DOUBLE:
                            size = 8;
                            break;
                        case TIFF_NOTYPE:
                        default:
                            size = 1;
                            break;
                    }

                    {
                        tmsize_t array_size;
                        array_size = _TIFFMultiplySSize(NULL, (tmsize_t)wc,
                                                        size, "tag array size");
                        if (array_size == 0)
                        {
                            fprintf(stderr, "Invalid size for %s tag\n",
                                    tagname);
                            return EXIT_FAILURE;
                        }
                        array = limitMalloc(array_size);
                    }
                    if (!array)
                    {
                        fprintf(stderr, "No space for %s tag\n", tagname);
                        return EXIT_FAILURE;
                    }

                    switch (TIFFFieldDataType(fip))
                    {
                        case TIFF_BYTE:
                            for (i = 0; i < wc; i++)
                            {
                                ((uint8_t *)array)[i] =
                                    (uint8_t)atoi(argv[arg_index + i]);
                            }
                            break;
                        case TIFF_SHORT:
                            for (i = 0; i < wc; i++)
                            {
                                ((uint16_t *)array)[i] =
                                    (uint16_t)atoi(argv[arg_index + i]);
                            }
                            break;
                        case TIFF_SBYTE:
                            for (i = 0; i < wc; i++)
                            {
                                ((int8_t *)array)[i] =
                                    (int8_t)atoi(argv[arg_index + i]);
                            }
                            break;
                        case TIFF_SSHORT:
                            for (i = 0; i < wc; i++)
                            {
                                ((int16_t *)array)[i] =
                                    (int16_t)atoi(argv[arg_index + i]);
                            }
                            break;
                        case TIFF_LONG:
                            for (i = 0; i < wc; i++)
                            {
                                ((uint32_t *)array)[i] =
                                    (uint32_t)atol(argv[arg_index + i]);
                            }
                            break;
                        case TIFF_SLONG:
                            for (i = 0; i < wc; i++)
                            {
                                ((int32_t *)array)[i] =
                                    (int32_t)atol(argv[arg_index + i]);
                            }
                            break;
                        case TIFF_IFD:
                            for (i = 0; i < wc; i++)
                            {
                                const uint64_t v = (uint64_t)strtoull(
                                    argv[arg_index + i], (char **)NULL, 10);
                                if (size == 8)
                                {
                                    ((uint64_t *)array)[i] = v;
                                }
                                else
                                {
                                    ((uint32_t *)array)[i] = (uint32_t)v;
                                }
                            }
                            break;
                        case TIFF_LONG8:
                            for (i = 0; i < wc; i++)
                            {
                                ((uint64_t *)array)[i] = (uint64_t)strtoll(
                                    argv[arg_index + i], (char **)NULL, 10);
                            }
                            break;
                        case TIFF_SLONG8:
                        case TIFF_IFD8:
                            for (i = 0; i < wc; i++)
                            {
                                ((int64_t *)array)[i] = strtoll(
                                    argv[arg_index + i], (char **)NULL, 10);
                            }
                            break;
                        case TIFF_DOUBLE:
                            for (i = 0; i < wc; i++)
                            {
                                ((double *)array)[i] =
                                    atof(argv[arg_index + i]);
                            }
                            break;
                        case TIFF_RATIONAL:
                        case TIFF_SRATIONAL:
                        case TIFF_FLOAT:
                            for (i = 0; i < wc; i++)
                            {
                                ((float *)array)[i] =
                                    (float)atof(argv[arg_index + i]);
                            }
                            break;
                        case TIFF_NOTYPE:
                        case TIFF_ASCII:
                        case TIFF_UNDEFINED:
                        default:
                            break;
                    }

                    if (TIFFFieldPassCount(fip))
                    {
                        ret = TIFFSetField(tiff, TIFFFieldTag(fip), wc, array);
                    }
                    else if (TIFFFieldTag(fip) == TIFFTAG_PAGENUMBER ||
                             TIFFFieldTag(fip) == TIFFTAG_HALFTONEHINTS ||
                             TIFFFieldTag(fip) == TIFFTAG_YCBCRSUBSAMPLING ||
                             TIFFFieldTag(fip) == TIFFTAG_DOTRANGE)
                    {
                        if (TIFFFieldDataType(fip) == TIFF_BYTE)
                        {
                            ret = TIFFSetField(tiff, TIFFFieldTag(fip),
                                               ((uint8_t *)array)[0],
                                               ((uint8_t *)array)[1]);
                        }
                        else if (TIFFFieldDataType(fip) == TIFF_SHORT)
                        {
                            ret = TIFFSetField(tiff, TIFFFieldTag(fip),
                                               ((uint16_t *)array)[0],
                                               ((uint16_t *)array)[1]);
                        }
                    }
                    else
                    {
                        ret = TIFFSetField(tiff, TIFFFieldTag(fip), array);
                    }

                    _TIFFfree(array);
                }
                else
                {
                    switch (TIFFFieldDataType(fip))
                    {
                        case TIFF_BYTE:
                        case TIFF_SHORT:
                        case TIFF_SBYTE:
                        case TIFF_SSHORT:
                            ret = TIFFSetField(tiff, TIFFFieldTag(fip),
                                               atoi(argv[arg_index]));
                            break;
                        case TIFF_LONG:
                        case TIFF_SLONG:
                            ret = TIFFSetField(tiff, TIFFFieldTag(fip),
                                               atol(argv[arg_index]));
                            break;
                        case TIFF_IFD:
                            /* The argument width follows the set/get type, as
                             * for the array above. */
                            if (TIFFFieldSetGetSize(fip) == 8)
                            {
                                ret = TIFFSetField(
                                    tiff, TIFFFieldTag(fip),
                                    (uint64_t)strtoull(argv[arg_index],
                                                       (char **)NULL, 10));
                            }
                            else
                            {
                                ret = TIFFSetField(
                                    tiff, TIFFFieldTag(fip),
                                    (uint32_t)strtoul(argv[arg_index],
                                                      (char **)NULL, 10));
                            }
                            break;
                        case TIFF_LONG8:
                        case TIFF_SLONG8:
                        case TIFF_IFD8:
                            ret = TIFFSetField(
                                tiff, TIFFFieldTag(fip),
                                strtoll(argv[arg_index], (char **)NULL, 10));
                            break;
                        case TIFF_DOUBLE:
                        case TIFF_RATIONAL:
                        case TIFF_SRATIONAL:
                        case TIFF_FLOAT:
                            ret = TIFFSetField(tiff, TIFFFieldTag(fip),
                                               atof(argv[arg_index]));
                            break;
                        case TIFF_NOTYPE:
                        case TIFF_ASCII:
                        case TIFF_UNDEFINED:
                        default:
                            break;
                    }
                }

                if (ret != 1)
                {
                    fprintf(stderr, "Failed to set %s\n", TIFFFieldName(fip));
                    return EXIT_FAILURE;
                }
                /* Leave arg_index at the last value, which the loop steps
                 * past, so that a following option is not skipped. */
                arg_index += wc - 1;
            }
        }
        else if (strcmp(argv[arg_index], "-sf") == 0 && arg_index < argc - 3)
        {
            FILE *fp;
            const TIFFField *fip;
            char *text;
            size_t len;
            int ret;
            int64_t fsize;

            arg_index++;
            fip = GetField(tiff, argv[arg_index]);

            if (!fip)
            {
                return EXIT_FAILURE;
            }

            if (TIFFFieldDataType(fip) != TIFF_ASCII)
            {
                fprintf(stderr,
                        "Only ASCII tags can be set from file. "
                        "%s is not ASCII tag.\n",
                        TIFFFieldName(fip));
                return EXIT_FAILURE;
            }

            arg_index++;
            fp = fopen(argv[arg_index], "rt");
            if (fp == NULL)
            {
                fprintf(stderr, "%s: %s\n", argv[arg_index], strerror(errno));
                return EXIT_FAILURE;
            }

            /* Get file size and enlarge it for some space in buffer.
             * Maximum ASCII tag size is limited by uint32_t count.
             */
            TIFFfseek(fp, 0L, SEEK_END);
            fsize = TIFFftell(fp) + 1;
            TIFFfseek(fp, 0L, SEEK_SET);

            /* for x32 tmsize_t is only int32_t. The - 1 is just here to make
             * Coverity Scan happy on 64 bit builds where the condition would
             * be always true otherwise.
             */
            if (fsize > TIFF_TMSIZE_T_MAX - 1 || fsize <= 0)
            {
                fprintf(
                    stderr,
                    "Contents of %s is too large to store in an ASCII tag.\n",
                    argv[arg_index]);
                fclose(fp);
                return EXIT_FAILURE;
            }
            text = (char *)limitMalloc((tmsize_t)fsize);
            if (text == NULL)
            {
                fprintf(stderr, "Memory allocation error\n");
                fclose(fp);
                return EXIT_FAILURE;
            }
            len = fread(text, 1, (size_t)(fsize - 1), fp);
            text[len] = '\0';

            fclose(fp);

            if (TIFFFieldPassCount(fip))
            {
                ret =
                    TIFFSetField(tiff, TIFFFieldTag(fip), (uint16_t)len, text);
            }
            else
            {
                ret = TIFFSetField(tiff, TIFFFieldTag(fip), text);
            }
            if (!ret)
            {
                fprintf(stderr, "Failed to set %s from file %s\n",
                        TIFFFieldName(fip), argv[arg_index]);
                _TIFFfree(text);
                return EXIT_FAILURE;
            }

            _TIFFfree(text);
            arg_index++;
        }
        else if (strcmp(argv[arg_index], "-m") == 0)
        {
            arg_index++;
            if (!TIFFToolsParseMemoryLimitMiB(argv[arg_index], &maxMalloc))
            {
                usage(EXIT_FAILURE);
            }
        }
        else if (IsHelpOption(argv[arg_index]))
        {
            usage(EXIT_SUCCESS);
        }
        else
        {
            fprintf(stderr,
                    "Unrecognised option: %s  or too few parameters left "
                    "for this option.\n",
                    argv[arg_index]);
            usage(EXIT_FAILURE);
        }
    }

    if (!TIFFRewriteDirectory(tiff))
    {
        /* TIFFRewriteDirectory() has reported the error. */
        return EXIT_FAILURE;
    }
    TIFFClose(tiff);
    return EXIT_SUCCESS;
}
