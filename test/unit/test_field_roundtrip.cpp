/*
 * White-box tests of the field tables (tif_dirinfo.c) and the
 * write-everything/read-everything round trips built on them.
 *
 * Three retired plain-C programs share this machinery — they all walk
 * libtiff's TIFFFieldArray tables via set_get_field_type, write every tag
 * with generated values and read them back with a RATIONAL_EPS tolerance:
 *
 *  - test_write_read_tags.c: tag definition consistency (readcount ==
 *    writecount, passcount flags, set_get_field_type fit) and a write/read
 *    of most tags in the main, GPS and EXIF tables.
 *  - custom_dir_EXIF_231.c: EXIF 2.31 and GPS custom directories with
 *    hand-picked values, plus DNG-ish rational main-IFD tags.
 *  - rational_precision2double.c: the Rational2Double interface for custom
 *    RATIONAL tags (extender tags 60000-60003 and a walk of all custom
 *    rational tags).
 *
 * The suite links against tiff_unit: _TIFFGetFields(), _TIFFGetGpsFields(),
 * _TIFFGetExifFields() are exported, but _TIFFMergeFields() and the
 * TIFFField/TIFFFieldArray struct layout are internal.
 *
 * The tag extender is process-global, and every test in this executable
 * runs in one process: extenders are only installed through ExtenderGuard,
 * which restores the previous one even when an assertion fails.
 */

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_test_support.h"

#include "tiffio.h"
#include "tiffiop.h"

#include "tif_dir.h"

namespace
{

using tifftest::ErrorCapture;
using tifftest::MemoryTiff;
using tifftest::RawTiff;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

/* Reduced difference of rational values, approx 3.3e-5. */
constexpr double kRationalEps = 1.0 / 30000.0;

/*
 * Installs an extender for its lifetime and restores the previous one on
 * destruction.  The previous extender is stored in *parentSlot for the
 * extender to chain to.
 */
class ExtenderGuard
{
  public:
    ExtenderGuard(TIFFExtendProc ext, TIFFExtendProc *parentSlot)
        : prev_(TIFFSetTagExtender(ext)), slot_(parentSlot)
    {
        if (slot_)
        {
            *slot_ = prev_;
        }
    }

    ~ExtenderGuard()
    {
        TIFFSetTagExtender(prev_);
        if (slot_)
        {
            *slot_ = nullptr;
        }
    }

    ExtenderGuard(const ExtenderGuard &) = delete;
    ExtenderGuard &operator=(const ExtenderGuard &) = delete;

  private:
    TIFFExtendProc prev_;
    TIFFExtendProc *slot_;
};

bool tagIsInList(uint32_t tag, const uint32_t *list, size_t n)
{
    for (size_t i = 0; list != nullptr && i < n; i++)
    {
        if (tag == list[i])
        {
            return true;
        }
    }
    return false;
}

/* ===================================================================== */
/* ported from test/test_write_read_tags.c                               */
/* ===================================================================== */

/*
 * Tags whose definitions do not follow the rules for readcount /
 * writecount / set_get_field_type / passcount flag.  Most of them are
 * handled by LibTIFF in special cases anyway, so the tag definition is
 * irrelevant.
 */
const uint32_t kTagsNotFollowPasscountRules[] = {
    TIFFTAG_STRIPOFFSETS,      TIFFTAG_STRIPBYTECOUNTS,
    TIFFTAG_MINSAMPLEVALUE,    TIFFTAG_MAXSAMPLEVALUE,
    TIFFTAG_FREEOFFSETS,       TIFFTAG_FREEBYTECOUNTS,
    TIFFTAG_GRAYRESPONSECURVE, TIFFTAG_TRANSFERFUNCTION,
    TIFFTAG_COLORMAP,          TIFFTAG_SAMPLEFORMAT,
    TIFFTAG_SMINSAMPLEVALUE,   TIFFTAG_SMAXSAMPLEVALUE,
    TIFFTAG_DATATYPE,          TIFFTAG_TILEOFFSETS,
    TIFFTAG_TILEBYTECOUNTS,    TIFFTAG_PERSAMPLE};

/*
 * Tags which must not be written with arbitrary values by the all-tags
 * walk: they are written explicitly (like the basic TIFF tags), written
 * automatically by LibTIFF (e.g. NumberOfInks), have some special
 * characteristics, or their write procedure is not supported by the walk.
 */
const uint32_t kTagsNotToWrite[] = {TIFFTAG_OSUBFILETYPE,
                                    TIFFTAG_STRIPOFFSETS,
                                    TIFFTAG_COMPRESSION,
                                    TIFFTAG_STRIPBYTECOUNTS,
                                    TIFFTAG_IMAGEWIDTH,
                                    TIFFTAG_IMAGELENGTH,
                                    TIFFTAG_BITSPERSAMPLE,
                                    TIFFTAG_SAMPLESPERPIXEL,
                                    TIFFTAG_ROWSPERSTRIP,
                                    TIFFTAG_PLANARCONFIG,
                                    TIFFTAG_PHOTOMETRIC,
                                    TIFFTAG_FREEOFFSETS,
                                    TIFFTAG_FREEBYTECOUNTS,
                                    TIFFTAG_GRAYRESPONSEUNIT,
                                    TIFFTAG_GRAYRESPONSECURVE,
                                    TIFFTAG_TRANSFERFUNCTION,
                                    TIFFTAG_COLORMAP,
                                    TIFFTAG_COLORRESPONSEUNIT,
                                    TIFFTAG_TILEWIDTH,
                                    TIFFTAG_TILELENGTH,
                                    TIFFTAG_TILEOFFSETS,
                                    TIFFTAG_TILEBYTECOUNTS,
                                    TIFFTAG_SUBIFD,
                                    TIFFTAG_NUMBEROFINKS,
                                    TIFFTAG_GPSIFD,
                                    TIFFTAG_EXIFIFD,
                                    TIFFTAG_DATATYPE,
                                    TIFFTAG_MATTEING};

/*
 * The three definition checks of testPasscountFlag(): readcount equals
 * writecount, the passcount flag matches the writecount, and the
 * writecount fits the set_get_field_type.
 */
void checkPasscountRules(const char *label, const TIFFFieldArray *fields,
                         const uint32_t *excluded, size_t nExcluded)
{
    SCOPED_TRACE(label);
    const uint32_t nTags = fields->count;

    /* ReadCount equals WriteCount. */
    for (uint32_t t = 0; t < nTags; t++)
    {
        const TIFFField &f = fields->fields[t];
        if (tagIsInList(f.field_tag, excluded, nExcluded))
        {
            continue;
        }
        EXPECT_EQ(f.field_writecount, f.field_readcount)
            << "write/readcount mismatch for tag " << f.field_name;
    }

    /* Passcount flag set according to the writecount value. */
    for (uint32_t t = 0; t < nTags; t++)
    {
        const TIFFField &f = fields->fields[t];
        if (tagIsInList(f.field_tag, excluded, nExcluded))
        {
            continue;
        }
        if (f.field_writecount < 0)
        {
            if (f.field_type != TIFF_ASCII && f.field_passcount == 0)
            {
                ADD_FAILURE()
                    << "passcount flag for variable-count tag " << f.field_name
                    << " should be TRUE"
                    << (f.field_readcount == TIFF_SPP ? " (TIFF_SPP)" : "");
            }
            else if (f.field_type == TIFF_ASCII &&
                     f.set_get_field_type == TIFF_SETGET_ASCII &&
                     f.field_writecount != TIFF_VARIABLE2 &&
                     f.field_passcount != 0)
            {
                ADD_FAILURE() << "passcount flag for ASCII tag " << f.field_name
                              << " should be FALSE";
            }
            else if (f.field_type == TIFF_ASCII &&
                     f.field_writecount == TIFF_VARIABLE2 &&
                     f.field_passcount == 0)
            {
                ADD_FAILURE()
                    << "passcount flag for ASCII 'TIFF_VARIABLE2' tag "
                    << f.field_name << " should be TRUE";
            }
        }
        else
        {
            EXPECT_EQ(f.field_passcount, 0)
                << "passcount flag for tag " << f.field_name
                << " should be FALSE";
            EXPECT_NE(f.field_writecount, 0)
                << "writecount for tag " << f.field_name
                << " shall not be zero";
        }
    }

    /* WriteCount fits the set_get_field_type. */
    for (uint32_t t = 0; t < nTags; t++)
    {
        const TIFFField &f = fields->fields[t];
        if (tagIsInList(f.field_tag, excluded, nExcluded))
        {
            continue;
        }
        if (f.field_writecount == TIFF_VARIABLE2 &&
            !(f.set_get_field_type >= TIFF_SETGET_C32_ASCII &&
              f.set_get_field_type <= TIFF_SETGET_C32_IFD8))
        {
            ADD_FAILURE() << "writecount " << f.field_writecount << " for tag "
                          << f.field_name << " does not fit set_get_field_type "
                          << f.set_get_field_type
                          << "; should be TIFF_VARIABLE2";
        }
        else if (f.field_writecount == TIFF_VARIABLE &&
                 f.field_type != TIFF_ASCII &&
                 !(f.set_get_field_type >= TIFF_SETGET_C16_ASCII &&
                   f.set_get_field_type <= TIFF_SETGET_C16_IFD8))
        {
            /* Special case for tags defined with one value per sample:
             * readcount == TIFF_SPP. */
            if (f.field_readcount != TIFF_SPP)
            {
                ADD_FAILURE()
                    << "writecount " << f.field_writecount << " for tag "
                    << f.field_name << " does not fit set_get_field_type "
                    << f.set_get_field_type << "; should be TIFF_VARIABLE";
            }
        }
        else if (f.field_writecount > 1 &&
                 !((f.set_get_field_type >= TIFF_SETGET_C0_ASCII &&
                    f.set_get_field_type <= TIFF_SETGET_C0_IFD8) ||
                   f.set_get_field_type == TIFF_SETGET_ASCII))
        {
            if (!(f.set_get_field_type == TIFF_SETGET_UINT16_PAIR &&
                  f.field_writecount == 2))
            {
                ADD_FAILURE()
                    << "writecount " << f.field_writecount << " for tag "
                    << f.field_name << " does not fit set_get_field_type "
                    << f.set_get_field_type << "; should be >1";
            }
        }
        else if (f.field_writecount == 1 &&
                 !(f.set_get_field_type >= TIFF_SETGET_UNDEFINED &&
                   f.set_get_field_type <= TIFF_SETGET_INT))
        {
            ADD_FAILURE() << "writecount " << f.field_writecount << " for tag "
                          << f.field_name << " does not fit set_get_field_type "
                          << f.set_get_field_type << "; should be 1";
        }
    }
}

TEST(FieldRoundtrip, DefinitionsConsistent)
{
    checkPasscountRules(
        "TIFF tags", _TIFFGetFields(), kTagsNotFollowPasscountRules,
        sizeof(kTagsNotFollowPasscountRules) / sizeof(uint32_t));
    checkPasscountRules("GPS tags", _TIFFGetGpsFields(), nullptr, 0);
    checkPasscountRules("EXIF tags", _TIFFGetExifFields(), nullptr, 0);
}

/*
 * The write-everything/read-everything round trip of
 * test_write_read_tags.c: a 1x1 RGB image whose main, GPS and EXIF
 * directories carry nearly every tag the field tables define, written
 * with generated values and read back with RATIONAL_EPS tolerance.
 */
class AllTagsRoundtrip : public ::testing::Test
{
  protected:
    static constexpr int kNSize = 400;
    static constexpr uint32_t kVariableArraySize = 6;
    static constexpr uint16_t kSpp = 3;
    static constexpr int kNInks = 3;

    void SetUp() override
    {
        text_.resize(kNSize);
        for (int i = 0; i < kNSize; i++)
        {
            char buf[64];
            snprintf(buf, sizeof(buf),
                     "N%d-String-%d_tttttttttttttttttttttttttttttx", i, i);
            text_[i] = buf;
        }
        for (int i = 0; i < kNSize; i++)
        {
            charW_[i] = (char)(i + 1);
        }
        for (int i = 0; i < kNSize; i++)
        {
            shortW_[i] = (short)((i + 1) * 7);
        }
        for (int i = 0; i < kNSize; i++)
        {
            int32W_[i] = (i + 1) * 133;
        }
        for (int i = 0; i < kNSize; i++)
        {
            floatW_[i] = (float)((i + 1) * 133) / 3.3f;
        }
        for (int i = 0; i < kNSize; i++)
        {
            doubleW_[i] = (double)((i + 1) * 3689) / 4.5697;
        }
    }

    /*
     * Writes all tags within the field array according to their
     * set_get_field_type, except tags in kTagsNotToWrite.  `i` indexes the
     * generated value arrays and keeps running across directories.
     */
    void writeAllTags(TIFF *tif, const TIFFFieldArray *fields,
                      const uint32_t *skip, size_t nSkip, uint32_t &iCnt)
    {
        const uint32_t nTags = fields->count;
        uint32_t i = iCnt;
        for (uint32_t t = 0; t < nTags; i++, t++)
        {
            bool deferredSetField = false;
            uint32_t variableArrayCount = kVariableArraySize;
            const TIFFField &f = fields->fields[t];
            const uint32_t tTag = f.field_tag;
            if (tagIsInList(tTag, skip, nSkip))
            {
                continue;
            }
            const short tWriteCount = f.field_writecount;
            const TIFFSetGetFieldType tSetFieldType = f.set_get_field_type;
            void *pVoid = nullptr;
            SCOPED_TRACE(f.field_name ? f.field_name : "(unnamed)");

            switch (tSetFieldType)
            {
                case TIFF_SETGET_ASCII:
                {
                    /* Either the string length is fixed in field_writecount
                     * or a NUL-terminated string is used.  Shorter strings
                     * need a NUL, so the string is copied. */
                    uint32_t n;
                    if (tWriteCount > 0)
                    {
                        n = (uint32_t)(tWriteCount - 1);
                    }
                    else
                    {
                        n = (uint32_t)text_[i].size() - 1;
                    }
                    char buf[2000];
                    n = n >= sizeof(buf) ? (uint32_t)sizeof(buf) - 1 : n;
                    strncpy(buf, text_[i].c_str(), n);
                    buf[n] = 0;
                    ASSERT_EQ(TIFFSetField(tif, tTag, buf), 1);
                    break;
                }
                case TIFF_SETGET_C16_ASCII:
                    if (tTag == TIFFTAG_INKNAMES)
                    {
                        ASSERT_EQ(TIFFSetField(tif, tTag,
                                               (int)sizeof(kInkNamesW),
                                               kInkNamesW),
                                  1);
                    }
                    break;
                case TIFF_SETGET_UINT8:
                case TIFF_SETGET_UINT16:
                case TIFF_SETGET_UINT32:
                case TIFF_SETGET_INT:
                case TIFF_SETGET_UNDEFINED:
                    /* All these can be written with an int parameter; only
                     * the value range has to be in line. */
                    if (tSetFieldType == TIFF_SETGET_UINT8 && int32W_[i] > 255)
                    {
                        int32W_[i] = 255;
                    }
                    else if (tSetFieldType == TIFF_SETGET_UINT16 &&
                             int32W_[i] > 65535)
                    {
                        int32W_[i] = 65535;
                    }
                    if (tTag == TIFFTAG_FILLORDER)
                    {
                        int32W_[i] = 1;
                    }
                    if (tTag == TIFFTAG_ORIENTATION)
                    {
                        int32W_[i] = 7;
                    }
                    if (tTag == TIFFTAG_RESOLUTIONUNIT)
                    {
                        int32W_[i] = 3;
                    }
                    if (tTag == TIFFTAG_SAMPLEFORMAT)
                    {
                        int32W_[i] = SAMPLEFORMAT_UINT;
                    }
                    ASSERT_EQ(TIFFSetField(tif, tTag, int32W_[i]), 1);
                    break;
                case TIFF_SETGET_UINT16_PAIR:
                    if (int32W_[i] > 65535)
                    {
                        int32W_[i] = 65535;
                    }
                    ASSERT_EQ(TIFFSetField(tif, tTag, 7, int32W_[i]), 1);
                    break;
                case TIFF_SETGET_UINT64:
                case TIFF_SETGET_IFD8:
                    /* IFD8 is uint64_t but only uint32-sized values are
                     * written, even for BigTIFF; cast for x32 va_arg
                     * promotion. */
                    ASSERT_EQ(TIFFSetField(tif, tTag, (uint64_t)int32W_[i]), 1);
                    break;
                case TIFF_SETGET_SINT8:
                case TIFF_SETGET_SINT16:
                case TIFF_SETGET_SINT32:
                    ASSERT_EQ(TIFFSetField(tif, tTag, -1.0 * int32W_[i]), 1);
                    break;
                case TIFF_SETGET_FLOAT:
                case TIFF_SETGET_DOUBLE:
                    if (tWriteCount == 1)
                    {
                        ASSERT_EQ(TIFFSetField(tif, tTag, doubleW_[i]), 1);
                    }
                    else if (f.field_readcount == TIFF_SPP)
                    {
                        /* Tags written per SamplesPerPixel. */
                        if (tTag == TIFFTAG_SMINSAMPLEVALUE ||
                            tTag == TIFFTAG_SMAXSAMPLEVALUE)
                        {
                            doubleW_[i] = 250;
                        }
                        ASSERT_EQ(TIFFSetField(tif, tTag, doubleW_[i]), 1);
                    }
                    else
                    {
                        ADD_FAILURE() << "writecount for set_get_field_type "
                                      << tSetFieldType << " should be 1";
                    }
                    break;
                /* _Cxx_ defines the presence and size of the count
                 * parameter: C0 = none (fixed array), C16 = uint16_t,
                 * C32 = uint32_t. */
                case TIFF_SETGET_C0_FLOAT:
                case TIFF_SETGET_C16_FLOAT:
                case TIFF_SETGET_C32_FLOAT:
                    pVoid = &floatW_[i];
                    deferredSetField = true;
                    break;
                case TIFF_SETGET_C0_DOUBLE:
                case TIFF_SETGET_C16_DOUBLE:
                case TIFF_SETGET_C32_DOUBLE:
                    pVoid = &doubleW_[i];
                    deferredSetField = true;
                    break;
                case TIFF_SETGET_C0_UINT8:
                case TIFF_SETGET_C0_SINT8:
                case TIFF_SETGET_C16_UINT8:
                case TIFF_SETGET_C16_SINT8:
                case TIFF_SETGET_C32_UINT8:
                case TIFF_SETGET_C32_SINT8:
                    pVoid = &charW_[i];
                    deferredSetField = true;
                    break;
                case TIFF_SETGET_C0_UINT16:
                case TIFF_SETGET_C0_SINT16:
                case TIFF_SETGET_C16_UINT16:
                case TIFF_SETGET_C16_SINT16:
                case TIFF_SETGET_C32_UINT16:
                case TIFF_SETGET_C32_SINT16:
                    if (tTag == TIFFTAG_EXTRASAMPLES)
                    {
                        variableArrayCount = 1;
                        shortW_[i] = 2;
                    }
                    pVoid = &shortW_[i];
                    deferredSetField = true;
                    break;
                case TIFF_SETGET_C0_UINT32:
                case TIFF_SETGET_C0_SINT32:
                case TIFF_SETGET_C16_UINT32:
                case TIFF_SETGET_C16_SINT32:
                case TIFF_SETGET_C32_UINT32:
                case TIFF_SETGET_C32_SINT32:
                    pVoid = &int32W_[i];
                    deferredSetField = true;
                    break;
                case TIFF_SETGET_C16_IFD8:
                    if (tTag == TIFFTAG_EXTRACAMERAPROFILES)
                    {
                        uint64_t a = 18;
                        ASSERT_EQ(TIFFSetField(tif, tTag, 1, &a), 1);
                    }
                    else
                    {
                        pVoid = &int32W_[i];
                        deferredSetField = true;
                    }
                    break;
                case TIFF_SETGET_SINT64:
                case TIFF_SETGET_C0_ASCII:
                case TIFF_SETGET_C0_UINT64:
                case TIFF_SETGET_C0_SINT64:
                case TIFF_SETGET_C0_IFD8:
                case TIFF_SETGET_C16_UINT64:
                case TIFF_SETGET_C16_SINT64:
                case TIFF_SETGET_C32_ASCII:
                case TIFF_SETGET_C32_UINT64:
                case TIFF_SETGET_C32_SINT64:
                case TIFF_SETGET_C32_IFD8:
                case TIFF_SETGET_OTHER:
                    /* Not applicable for this walk.  TIFF_SETGET_OTHER
                     * (TransferFunction and ColorMap) is not written by
                     * the walk (and excluded by kTagsNotToWrite). */
                    break;
                default:
                    ADD_FAILURE() << "set_get_field_type " << tSetFieldType
                                  << " not handled in the writing switch";
            }

            if (deferredSetField)
            {
                ASSERT_NE(tWriteCount, 1)
                    << "writecount for set_get_field_type " << tSetFieldType
                    << " should be -1 or greater than 1";
                if (tWriteCount > 1)
                {
                    /* Fixed array, size defined in field_writecount. */
                    ASSERT_EQ(TIFFSetField(tif, tTag, pVoid), 1);
                }
                else
                {
                    /* Variable array of kVariableArraySize, apart from the
                     * few exceptions set above. */
                    ASSERT_EQ(
                        TIFFSetField(tif, tTag, variableArrayCount, pVoid), 1);
                }
            }
        }
        iCnt = i;
    }

    /*
     * Reads all tags within the field array and compares against the
     * values writeAllTags() wrote, with RATIONAL_EPS tolerance for
     * rationals.
     */
    void readAllTags(TIFF *tif, const TIFFFieldArray *fields,
                     const uint32_t *skip, size_t nSkip, uint32_t &iCnt)
    {
        union
        {
            int32_t Int32;
            short Short1;
            short Short2[2];
            char Char[4];
        } unionInt32;
        void *pVoidArray = nullptr;
        char *pAscii = nullptr;
        char charArray[2000];
        short shortArray[2 * kNSize];
        int32_t int32Array[2 * kNSize];
        float floatArray[2 * kNSize];
        double doubleArray[2 * kNSize];

        const uint32_t nTags = fields->count;
        uint32_t i = iCnt;
        for (uint32_t t = 0; t < nTags; t++, i++)
        {
            const TIFFField &f = fields->fields[t];
            const uint32_t tTag = f.field_tag;
            const TIFFDataType tType = f.field_type;
            const short tWriteCount = f.field_writecount;
            const TIFFSetGetFieldType tSetFieldType = f.set_get_field_type;
            if (tagIsInList(tTag, skip, nSkip))
            {
                continue;
            }
            SCOPED_TRACE(f.field_name ? f.field_name : "(unnamed)");

            double dblDiffLimit;
            switch (tSetFieldType)
            {
                case TIFF_SETGET_ASCII:
                {
                    ASSERT_EQ(TIFFGetField(tif, tTag, &pAscii), 1);
                    strncpy(charArray, pAscii, sizeof(charArray) - 1u);
                    charArray[sizeof(charArray) - 1u] = '\0';
                    int32_t n;
                    if (tWriteCount > 0)
                    {
                        n = tWriteCount - 1;
                    }
                    else
                    {
                        n = (int32_t)strlen(charArray);
                    }
                    EXPECT_EQ(strncmp(charArray, text_[i].c_str(), (size_t)n),
                              0)
                        << "read \"" << charArray << "\", set \"" << text_[i]
                        << "\"";
                    break;
                }
                case TIFF_SETGET_C16_ASCII:
                    if (tTag == TIFFTAG_INKNAMES)
                    {
                        ASSERT_EQ(TIFFGetField(tif, tTag, &pVoidArray), 1);
                        EXPECT_EQ(_TIFFmemcmp(kInkNamesW, pVoidArray,
                                              sizeof(kInkNamesW)),
                                  0);
                    }
                    break;
                case TIFF_SETGET_UINT8:
                case TIFF_SETGET_SINT8:
                {
                    char v = 0;
                    ASSERT_EQ(TIFFGetField(tif, tTag, &v), 1);
                    EXPECT_EQ((int32_t)v, (char)int32W_[i]);
                    break;
                }
                case TIFF_SETGET_UINT16:
                case TIFF_SETGET_SINT16:
                {
                    short v = 0;
                    ASSERT_EQ(TIFFGetField(tif, tTag, &v), 1);
                    EXPECT_EQ((int32_t)v, (short)int32W_[i]);
                    break;
                }
                case TIFF_SETGET_UINT16_PAIR:
                {
                    short v[2] = {0, 0};
                    ASSERT_EQ(TIFFGetField(tif, tTag, &v[0], &v[1]), 1);
                    EXPECT_EQ(v[0], 7);
                    EXPECT_EQ(v[1], int32W_[i]);
                    break;
                }
                case TIFF_SETGET_UINT32:
                case TIFF_SETGET_SINT32:
                case TIFF_SETGET_INT:
                {
                    uint32_t v = 0;
                    ASSERT_EQ(TIFFGetField(tif, tTag, &v), 1);
                    if ((int32_t)v != int32W_[i])
                    {
                        uint32_t depth;
                        if (tTag == TIFFTAG_TILEDEPTH &&
                            TIFFGetField(tif, TIFFTAG_IMAGEDEPTH, &depth))
                        {
                            /* At directory re-reading, td_tiledepth is set
                             * to td_imagedepth. */
                            EXPECT_EQ(v, depth);
                        }
                        else
                        {
                            ADD_FAILURE() << "read " << (int32_t)v << ", set "
                                          << int32W_[i];
                        }
                    }
                    break;
                }
                case TIFF_SETGET_IFD8:
                {
                    uint64_t v = 0;
                    ASSERT_EQ(TIFFGetField(tif, tTag, &v), 1);
                    EXPECT_EQ(v, (uint64_t)int32W_[i]);
                    break;
                }
                case TIFF_SETGET_C16_IFD8:
                    ASSERT_EQ(TIFFGetField(tif, tTag, &unionInt32, &pVoidArray),
                              1);
                    if (tTag == TIFFTAG_EXTRACAMERAPROFILES)
                    {
                        const uint64_t v = *(uint64_t *)pVoidArray;
                        EXPECT_TRUE(unionInt32.Short1 == 1 || v == 18);
                    }
                    else
                    {
                        ADD_FAILURE() << "TIFF_SETGET_C16_IFD8 arrays not "
                                         "supported by this walk";
                    }
                    break;
                case TIFF_SETGET_FLOAT:
                {
                    float v = 0.0f;
                    ASSERT_EQ(TIFFGetField(tif, tTag, &v), 1);
                    if (tType == TIFF_RATIONAL || tType == TIFF_SRATIONAL)
                    {
                        dblDiffLimit = kRationalEps * doubleW_[i];
                    }
                    else
                    {
                        dblDiffLimit = 1e-3;
                    }
                    const double dblDiff = (double)v - doubleW_[i];
                    if (fabs(dblDiff) > fabs(dblDiffLimit))
                    {
                        /* EXIFTAG_SUBJECTDISTANCE: -1.0 means a numerator
                         * of 0xFFFFFFFF, i.e. infinite distance. */
                        EXPECT_TRUE(tTag == EXIFTAG_SUBJECTDISTANCE &&
                                    TIFF_FLOAT_EQ(v, -1.0f))
                            << "read " << v << ", set " << doubleW_[i];
                    }
                    break;
                }
                case TIFF_SETGET_DOUBLE:
                {
                    double v = 0.0;
                    ASSERT_EQ(TIFFGetField(tif, tTag, &v), 1);
                    if (tType == TIFF_RATIONAL || tType == TIFF_SRATIONAL)
                    {
                        dblDiffLimit = kRationalEps * doubleW_[i];
                    }
                    else
                    {
                        dblDiffLimit = 1e-6;
                    }
                    const double dblDiff = v - doubleW_[i];
                    if (fabs(dblDiff) > fabs(dblDiffLimit))
                    {
                        EXPECT_TRUE(tTag == EXIFTAG_SUBJECTDISTANCE &&
                                    TIFF_DOUBLE_EQ(v, -1.0))
                            << "read " << v << ", set " << doubleW_[i];
                    }
                    break;
                }
                case TIFF_SETGET_C0_FLOAT:
                case TIFF_SETGET_C0_DOUBLE:
                case TIFF_SETGET_C16_FLOAT:
                case TIFF_SETGET_C16_DOUBLE:
                case TIFF_SETGET_C32_FLOAT:
                case TIFF_SETGET_C32_DOUBLE:
                case TIFF_SETGET_C0_UINT8:
                case TIFF_SETGET_C0_SINT8:
                case TIFF_SETGET_C16_UINT8:
                case TIFF_SETGET_C16_SINT8:
                case TIFF_SETGET_C32_UINT8:
                case TIFF_SETGET_C32_SINT8:
                case TIFF_SETGET_C0_UINT16:
                case TIFF_SETGET_C0_SINT16:
                case TIFF_SETGET_C16_UINT16:
                case TIFF_SETGET_C16_SINT16:
                case TIFF_SETGET_C32_UINT16:
                case TIFF_SETGET_C32_SINT16:
                case TIFF_SETGET_C0_UINT32:
                case TIFF_SETGET_C0_SINT32:
                case TIFF_SETGET_C16_UINT32:
                case TIFF_SETGET_C16_SINT32:
                case TIFF_SETGET_C32_UINT32:
                case TIFF_SETGET_C32_SINT32:
                {
                    ASSERT_NE(tWriteCount, 1)
                        << "writecount for set_get_field_type " << tSetFieldType
                        << " should not be 1";
                    int32_t n;
                    if (tWriteCount > 1)
                    {
                        /* Fixed array, size in field_writecount. */
                        ASSERT_EQ(TIFFGetField(tif, tTag, &pVoidArray), 1);
                        n = tWriteCount;
                    }
                    else
                    {
                        /* Variable array: the count parameter is uint16_t
                         * or uint32_t depending on _Cxx_. */
                        ASSERT_EQ(
                            TIFFGetField(tif, tTag, &unionInt32, &pVoidArray),
                            1);
                        if (tSetFieldType == TIFF_SETGET_C32_UINT8 ||
                            tSetFieldType == TIFF_SETGET_C32_SINT8 ||
                            tSetFieldType == TIFF_SETGET_C32_UINT16 ||
                            tSetFieldType == TIFF_SETGET_C32_SINT16 ||
                            tSetFieldType == TIFF_SETGET_C32_UINT32 ||
                            tSetFieldType == TIFF_SETGET_C32_SINT32 ||
                            tSetFieldType == TIFF_SETGET_C32_FLOAT ||
                            tSetFieldType == TIFF_SETGET_C32_DOUBLE)
                        {
                            n = unionInt32.Int32;
                        }
                        else
                        {
                            n = unionInt32.Short1;
                        }
                    }
                    if (tSetFieldType == TIFF_SETGET_C0_FLOAT ||
                        tSetFieldType == TIFF_SETGET_C16_FLOAT ||
                        tSetFieldType == TIFF_SETGET_C32_FLOAT)
                    {
                        memcpy(&floatArray, pVoidArray,
                               (size_t)n * sizeof(floatArray[0]));
                        if (tType == TIFF_RATIONAL || tType == TIFF_SRATIONAL)
                        {
                            dblDiffLimit = kRationalEps * doubleW_[i];
                        }
                        else
                        {
                            dblDiffLimit = 1e-6;
                        }
                        for (int32_t j = 0; j < n; j++)
                        {
                            const double dblDiff =
                                (double)floatArray[j] -
                                (double)floatW_[i + (uint32_t)j];
                            EXPECT_LE(fabs(dblDiff), fabs(dblDiffLimit))
                                << "index " << j << ": read " << floatArray[j]
                                << ", set " << floatW_[i + (uint32_t)j];
                        }
                    }
                    else if (tSetFieldType == TIFF_SETGET_C0_DOUBLE ||
                             tSetFieldType == TIFF_SETGET_C16_DOUBLE ||
                             tSetFieldType == TIFF_SETGET_C32_DOUBLE)
                    {
                        memcpy(&doubleArray, pVoidArray,
                               (size_t)n * sizeof(doubleArray[0]));
                        if (tType == TIFF_RATIONAL || tType == TIFF_SRATIONAL)
                        {
                            dblDiffLimit = kRationalEps * doubleW_[i];
                        }
                        else
                        {
                            dblDiffLimit = 1e-6;
                        }
                        for (int32_t j = 0; j < n; j++)
                        {
                            const double dblDiff =
                                doubleArray[j] - doubleW_[i + (uint32_t)j];
                            EXPECT_LE(fabs(dblDiff), fabs(dblDiffLimit))
                                << "index " << j << ": read " << doubleArray[j]
                                << ", set " << doubleW_[i + (uint32_t)j];
                        }
                    }
                    else if (tSetFieldType == TIFF_SETGET_C0_UINT8 ||
                             tSetFieldType == TIFF_SETGET_C0_SINT8 ||
                             tSetFieldType == TIFF_SETGET_C16_UINT8 ||
                             tSetFieldType == TIFF_SETGET_C16_SINT8 ||
                             tSetFieldType == TIFF_SETGET_C32_UINT8 ||
                             tSetFieldType == TIFF_SETGET_C32_SINT8)
                    {
                        memcpy(&charArray, pVoidArray,
                               (size_t)n * sizeof(charArray[0]));
                        /* EXIF and GPS version tags were rewritten with
                         * their valid values after the walk. */
                        const char *expected;
                        if (tTag == EXIFTAG_EXIFVERSION)
                        {
                            expected = kExifVersion;
                        }
                        else if (tTag == GPSTAG_VERSIONID)
                        {
                            expected = kGpsVersion;
                        }
                        else
                        {
                            expected = &charW_[i];
                        }
                        for (int32_t j = 0; j < n; j++)
                        {
                            EXPECT_EQ(charArray[j], expected[j])
                                << "index " << j;
                        }
                    }
                    else if (tSetFieldType == TIFF_SETGET_C0_UINT16 ||
                             tSetFieldType == TIFF_SETGET_C0_SINT16 ||
                             tSetFieldType == TIFF_SETGET_C16_UINT16 ||
                             tSetFieldType == TIFF_SETGET_C16_SINT16 ||
                             tSetFieldType == TIFF_SETGET_C32_UINT16 ||
                             tSetFieldType == TIFF_SETGET_C32_SINT16)
                    {
                        memcpy(&shortArray, pVoidArray,
                               (size_t)n * sizeof(shortArray[0]));
                        for (int32_t j = 0; j < n; j++)
                        {
                            EXPECT_EQ(shortArray[j], shortW_[i + (uint32_t)j])
                                << "index " << j;
                        }
                    }
                    else
                    {
                        memcpy(&int32Array, pVoidArray,
                               (size_t)n * sizeof(int32Array[0]));
                        for (int32_t j = 0; j < n; j++)
                        {
                            EXPECT_EQ(int32Array[j], int32W_[i + (uint32_t)j])
                                << "index " << j;
                        }
                    }
                    break;
                }
                case TIFF_SETGET_UINT64:
                case TIFF_SETGET_SINT64:
                case TIFF_SETGET_C0_ASCII:
                case TIFF_SETGET_C0_UINT64:
                case TIFF_SETGET_C0_SINT64:
                case TIFF_SETGET_C0_IFD8:
                case TIFF_SETGET_C16_UINT64:
                case TIFF_SETGET_C16_SINT64:
                case TIFF_SETGET_C32_ASCII:
                case TIFF_SETGET_C32_UINT64:
                case TIFF_SETGET_C32_SINT64:
                case TIFF_SETGET_C32_IFD8:
                case TIFF_SETGET_OTHER:
                case TIFF_SETGET_UNDEFINED:
                    /* Not applicable for this walk; TIFF_SETGET_OTHER and
                     * TIFF_SETGET_UNDEFINED tags are not written to the
                     * file. */
                    break;
                default:
                    ADD_FAILURE() << "set_get_field_type " << tSetFieldType
                                  << " not handled in the reading switch";
            }
        }
        iCnt = i;
    }

    /* The whole write/read sequence of write_test_tiff(). */
    void runAllTags(const char *mode)
    {
        unsigned char buf[kSpp] = {0, 127, 255};
        uint32_t iDataCnt = 0;
        uint64_t dirOffsetGps = 0;
        uint64_t dirOffsetExif = 0;
        {
            TiffPtr tif = adopt(mem_.open(mode, cap_.options()));
            ASSERT_NE(tif, nullptr);
            TIFF *t = tif.get();
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 1), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 1), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, kSpp), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1), 1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB), 1);

            /* Dummy EXIF/GPS IFD offsets to reserve space for the final
             * values, which are properly written at the end. */
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_GPSIFD, (uint64_t)0), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_EXIFIFD, (uint64_t)0), 1);

            ASSERT_NO_FATAL_FAILURE(writeAllTags(
                t, _TIFFGetFields(), kTagsNotToWrite,
                sizeof(kTagsNotToWrite) / sizeof(uint32_t), iDataCnt));
            ASSERT_GE(TIFFWriteScanline(t, buf, 0, 0), 0);
            /* Save the main directory before it is changed: the
             * tif-structure is freshly initialized by any
             * "CreateDirectory". */
            ASSERT_EQ(TIFFWriteDirectory(t), 1);

            /* GPS directory. */
            ASSERT_EQ(TIFFCreateGPSDirectory(t), 0);
            ASSERT_NO_FATAL_FAILURE(
                writeAllTags(t, _TIFFGetGpsFields(), nullptr, 0, iDataCnt));
            /* Re-write a valid GPS version ID. */
            ASSERT_EQ(TIFFSetField(t, GPSTAG_VERSIONID, kGpsVersion), 1);
            ASSERT_EQ(TIFFWriteCustomDirectory(t, &dirOffsetGps), 1);
            ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_GPSIFD, dirOffsetGps), 1);
            ASSERT_EQ(TIFFWriteDirectory(t), 1);

            /* EXIF directory. */
            ASSERT_EQ(TIFFCreateEXIFDirectory(t), 0);
            ASSERT_NO_FATAL_FAILURE(writeAllTags(
                t, _TIFFGetExifFields(), kTagsNotToWrite,
                sizeof(kTagsNotToWrite) / sizeof(uint32_t), iDataCnt));
            /* A valid EXIF version is a 4-byte string. */
            ASSERT_EQ(TIFFSetField(t, EXIFTAG_EXIFVERSION, kExifVersion), 1);
            ASSERT_EQ(TIFFWriteCustomDirectory(t, &dirOffsetExif), 1);
            ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_EXIFIFD, dirOffsetExif), 1);
            ASSERT_EQ(TIFFWriteDirectory(t), 1);
        }

        /* Reading. */
        TiffPtr tif = adopt(mem_.open("r", cap_.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();

        uint32_t u32 = 0;
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_IMAGEWIDTH, &u32), 1);
        EXPECT_EQ(u32, 1u);
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_IMAGELENGTH, &u32), 1);
        EXPECT_EQ(u32, 1u);

        /* NumberOfInks is automatically set when InkNames is written. */
        uint16_t u16 = 0;
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_NUMBEROFINKS, &u16), 1);
        EXPECT_EQ(u16, kNInks);

        iDataCnt = 0;
        ASSERT_NO_FATAL_FAILURE(
            readAllTags(t, _TIFFGetFields(), kTagsNotToWrite,
                        sizeof(kTagsNotToWrite) / sizeof(uint32_t), iDataCnt));

        /* GPS directory (this replaces the main directory in memory). */
        uint64_t readDirOffset = 0;
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_GPSIFD, &readDirOffset), 1);
        ASSERT_EQ(TIFFReadGPSDirectory(t, readDirOffset), 1);
        ASSERT_NO_FATAL_FAILURE(
            readAllTags(t, _TIFFGetGpsFields(), nullptr, 0, iDataCnt));

        /* EXIF directory, reached from the main directory again. */
        ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_EXIFIFD, &readDirOffset), 1);
        ASSERT_EQ(TIFFReadEXIFDirectory(t, readDirOffset), 1);
        ASSERT_NO_FATAL_FAILURE(
            readAllTags(t, _TIFFGetExifFields(), nullptr, 0, iDataCnt));
    }

    /* EXIF 2.31 version is 4 characters of a string; the GPS version is 4
     * numbers.  The ink names string is separated but not closed with an
     * extra NUL, otherwise countInkNamesString() would count four inks. */
    static constexpr char kExifVersion[4] = {'0', '2', '3', '1'};
    static constexpr char kGpsVersion[4] = {2, 2, 0, 1};
    static constexpr char kInkNamesW[] = "Ink1\0Ink2\0Ink3";

    std::vector<std::string> text_;
    char charW_[kNSize];
    short shortW_[kNSize];
    int32_t int32W_[kNSize];
    float floatW_[kNSize];
    double doubleW_[kNSize];
    MemoryTiff mem_;
    ErrorCapture cap_;
};

TEST_F(AllTagsRoundtrip, Classic) { runAllTags("w+"); }

TEST_F(AllTagsRoundtrip, BigTiff) { runAllTags("w8"); }

/* ===================================================================== */
/* ported from test/custom_dir_EXIF_231.c                                */
/* ===================================================================== */

/*
 * EXIF 2.31 and GPS custom directories with hand-picked values, and some
 * DNG-ish rational main-IFD tags.  The GPS tags are written manually; the
 * EXIF tags with the same field-table walk as above but over the EXIF
 * array only, with its own value offsets (N_SIZE 120).
 */
class Exif231Roundtrip : public ::testing::Test
{
  protected:
    static constexpr int kNSize = 120;
    static constexpr int kVariableArraySize = 6;
    static constexpr uint16_t kSpp = 3;
    static constexpr double kPixarFovcotVal = 5.123456789123456789;
    static constexpr double kStonitsVal = 6.123456789123456789;
    static constexpr double kBestQualityScaleVal = 15.3;
    static constexpr double kGpsHPositioningErrorVal = 0.369;

    void SetUp() override
    {
        text_.resize(kNSize);
        for (int i = 0; i < kNSize; i++)
        {
            char buf[64];
            snprintf(buf, sizeof(buf),
                     "N%d-String-%d_tttttttttttttttttttttttttttttx", i, i);
            text_[i] = buf;
        }
        for (int i = 0; i < kNSize; i++)
        {
            charW_[i] = (char)(i + 1);
        }
        for (int i = 0; i < kNSize; i++)
        {
            shortW_[i] = (short)((i + 1) * 7);
        }
        for (int i = 0; i < kNSize; i++)
        {
            int32W_[i] = (i + 1) * 133;
        }
        for (int i = 0; i < kNSize; i++)
        {
            floatW_[i] = (float)((i + 1) * 133) / 3.3f;
        }
        for (int i = 0; i < kNSize; i++)
        {
            doubleW_[i] = (double)((i + 1) * 3689) / 4.5697;
        }
    }

    void run(const char *mode)
    {
        const unsigned char exifVersion[4] = {'0', '2', '3', '1'};
        const unsigned char gpsVersion[4] = {2, 2, 0, 1};
        const double gps1[3] = {1.0 / 7.0, 61.23456789012345, 62.0};
        const double gps2[3] = {1.0 / 19.0, 88.34434, 15.12345678901234567890};
        const double gpsTime[3] = {22.0, 17.0, 15.3456789};
        const double gpsAltitude = 3456.0;
        const double gpsDirection = 63.7;
        const float floatN1[3] = {1.0f / 7.0f, 61.23456789012345f, 62.3f};
        const float floatN2[3] = {-1.0f / 7.0f, -61.23456789012345f, -62.3f};
        const float resolutions[4] = {5.456789f, 6.666666f, 0.0033f,
                                      5.0f / 213.0f};
        unsigned char buf[kSpp] = {0, 127, 255};
        bool isRational2Double = false;
        uint64_t dirOffsetGps = 0;
        uint64_t dirOffsetExif = 0;

        {
            TiffPtr tif = adopt(mem_.open(mode, cap_.options()));
            ASSERT_NE(tif, nullptr);
            TIFF *t = tif.get();
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 1), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 1), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, kSpp), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1), 1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB), 1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_XRESOLUTION, (double)resolutions[0]),
                1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_YRESOLUTION, (double)resolutions[1]),
                1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_XPOSITION, (double)resolutions[2]), 1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_YPOSITION, (double)resolutions[3]), 1);

            /* Additional FIELD_CUSTOM tags checking the standard
             * interface. */
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_INKSET, 34), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_PIXAR_FOVCOT, kPixarFovcotVal),
                      1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_STONITS, kStonitsVal), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_YCBCRPOSITIONING, 5), 1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_BESTQUALITYSCALE, kBestQualityScaleVal),
                1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_BASELINENOISE, kBestQualityScaleVal),
                1);
            /* Variable arrays of SRATIONAL / RATIONAL floats, and a fixed
             * RATIONAL float array. */
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_DECODE, 3, floatN2), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_BLACKLEVEL, 3, floatN1), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_DEFAULTCROPSIZE, &floatW_[0]), 1);

            /* With the Rational2Double upgrade, RATIONAL FIELD_CUSTOM tags
             * changed from TIFF_SETGET_DOUBLE to TIFF_SETGET_FLOAT; the
             * GPS rationals are then written and read in double
             * precision. */
            const TIFFField *fip =
                TIFFFindField(t, TIFFTAG_BESTQUALITYSCALE, TIFF_ANY);
            ASSERT_NE(fip, nullptr);
            isRational2Double = fip->set_get_field_type != TIFF_SETGET_DOUBLE;

            /* Dummy EXIF/GPS IFD offsets to reserve space. */
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_GPSIFD, (uint64_t)0), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_EXIFIFD, (uint64_t)0), 1);
            ASSERT_GE(TIFFWriteScanline(t, buf, 0, 0), 0);

            /* GPS directory, filled manually. */
            ASSERT_EQ(TIFFWriteDirectory(t), 1);
            ASSERT_EQ(TIFFCreateGPSDirectory(t), 0);
            ASSERT_EQ(TIFFSetField(t, GPSTAG_VERSIONID, gpsVersion), 1);
            ASSERT_EQ(TIFFSetField(t, GPSTAG_LATITUDEREF, "N"), 1);
            if (!isRational2Double)
            {
                float f3[3];
                for (int j = 0; j < 3; j++)
                {
                    f3[j] = (float)gps1[j];
                }
                ASSERT_EQ(TIFFSetField(t, GPSTAG_LATITUDE, f3), 1);
            }
            else
            {
                ASSERT_EQ(TIFFSetField(t, GPSTAG_LATITUDE, gps1), 1);
            }
            ASSERT_EQ(TIFFSetField(t, GPSTAG_LONGITUDEREF, "W"), 1);
            if (!isRational2Double)
            {
                float f3[3];
                for (int j = 0; j < 3; j++)
                {
                    f3[j] = (float)gps2[j];
                }
                ASSERT_EQ(TIFFSetField(t, GPSTAG_LONGITUDE, f3), 1);
            }
            else
            {
                ASSERT_EQ(TIFFSetField(t, GPSTAG_LONGITUDE, gps2), 1);
            }
            /* AltitudeRef: default is above sea level. */
            ASSERT_EQ(TIFFSetField(t, GPSTAG_ALTITUDEREF, 0), 1);
            ASSERT_EQ(TIFFSetField(t, GPSTAG_ALTITUDE, gpsAltitude), 1);
            /* TimeStamp is only hh:mm:ss; see also the DateTime string. */
            ASSERT_EQ(TIFFSetField(t, GPSTAG_TIMESTAMP, gpsTime), 1);
            ASSERT_EQ(TIFFSetField(t, GPSTAG_DATESTAMP, "2012:11:04"), 1);
            ASSERT_EQ(TIFFSetField(t, GPSTAG_IMGDIRECTIONREF, "T"), 1);
            ASSERT_EQ(TIFFSetField(t, GPSTAG_IMGDIRECTION, gpsDirection), 1);
            /* Type TIFF_UNDEFINED. */
            ASSERT_EQ(TIFFSetField(t, GPSTAG_PROCESSINGMETHOD, 3, &charW_[10]),
                      1);
            ASSERT_EQ(TIFFSetField(t, GPSTAG_AREAINFORMATION, 4, &charW_[20]),
                      1);
            ASSERT_EQ(TIFFSetField(t, GPSTAG_DIFFERENTIAL, shortW_[5]), 1);
            /* GPSHPositioningError is new for EXIF 2.31; written in float
             * precision. */
            ASSERT_EQ(TIFFSetField(t, GPSTAG_GPSHPOSITIONINGERROR,
                                   (double)(float)kGpsHPositioningErrorVal),
                      1);
            ASSERT_EQ(TIFFWriteCustomDirectory(t, &dirOffsetGps), 1);
            ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_GPSIFD, dirOffsetGps), 1);

            /* EXIF directory, filled with the field-table walk. */
            ASSERT_EQ(TIFFWriteDirectory(t), 1);
            ASSERT_EQ(TIFFCreateEXIFDirectory(t), 0);
            ASSERT_NO_FATAL_FAILURE(writeExifTags(t));
            ASSERT_EQ(TIFFSetField(t, EXIFTAG_EXIFVERSION, exifVersion), 1);
            ASSERT_EQ(TIFFWriteCustomDirectory(t, &dirOffsetExif), 1);
            ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_EXIFIFD, dirOffsetExif), 1);
            ASSERT_EQ(TIFFWriteDirectory(t), 1);
        }

        /* Reading. */
        TiffPtr tif = adopt(mem_.open("r", cap_.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();

        union
        {
            double dbl;
            float flt1;
        } dblUnion;
        float auxFloat = 0.0f;
        double auxDouble = 0.0;
        uint32_t auxUint32 = 0;
        uint16_t count16 = 0;
        void *pVoidArray = nullptr;
        char *pAscii = nullptr;
        float floatArray[16];
        double doubleArray[16];
        double dblDiffLimit;

        ASSERT_EQ(TIFFGetField(t, TIFFTAG_IMAGEWIDTH, &auxUint32), 1);
        EXPECT_EQ(auxUint32, 1u);
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_IMAGELENGTH, &auxUint32), 1);
        EXPECT_EQ(auxUint32, 1u);

        /* PixarFovCot is a FLOAT FIELD_CUSTOM tag: written with double,
         * read with float. */
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_PIXAR_FOVCOT, &auxFloat), 1);
        EXPECT_TRUE(TIFF_FLOAT_EQ(auxFloat, (float)kPixarFovcotVal));

        ASSERT_EQ(TIFFGetField(t, TIFFTAG_BESTQUALITYSCALE, &auxFloat), 1);
        EXPECT_TRUE(TIFF_FLOAT_EQ(auxFloat, (float)kBestQualityScaleVal));

        ASSERT_EQ(TIFFGetField(t, TIFFTAG_BASELINENOISE, &dblUnion.dbl), 1);
        EXPECT_TRUE(TIFF_FLOAT_EQ(dblUnion.flt1, (float)kBestQualityScaleVal));

        /* Decode: variable SRATIONAL float array. */
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_DECODE, &count16, &pVoidArray), 1);
        ASSERT_LE(count16, 16);
        memcpy(&floatArray, pVoidArray, count16 * sizeof(floatArray[0]));
        for (int i = 0; i < count16; i++)
        {
            dblDiffLimit = kRationalEps * (double)floatN2[i];
            EXPECT_LE(fabs((double)floatArray[i] - (double)floatN2[i]),
                      fabs(dblDiffLimit))
                << "Decode index " << i;
        }

        ASSERT_EQ(TIFFGetField(t, TIFFTAG_BLACKLEVEL, &count16, &pVoidArray),
                  1);
        ASSERT_LE(count16, 16);
        memcpy(&floatArray, pVoidArray, count16 * sizeof(floatArray[0]));
        for (int i = 0; i < count16; i++)
        {
            dblDiffLimit = kRationalEps * (double)floatN1[i];
            EXPECT_LE(fabs((double)floatArray[i] - (double)floatN1[i]),
                      fabs(dblDiffLimit))
                << "BlackLevel index " << i;
        }

        /* DefaultCropSize: fixed RATIONAL float array of 2. */
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_DEFAULTCROPSIZE, &pVoidArray), 1);
        memcpy(&floatArray, pVoidArray, 2 * sizeof(floatArray[0]));
        for (int i = 0; i < 2; i++)
        {
            dblDiffLimit = kRationalEps * (double)floatW_[i];
            EXPECT_LE(fabs((double)floatArray[i] - (double)floatW_[i]),
                      fabs(dblDiffLimit))
                << "DefaultCropSize index " << i;
        }

        /* GPS directory (replaces the main directory in memory). */
        uint64_t readDirOffset = 0;
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_GPSIFD, &readDirOffset), 1);
        ASSERT_EQ(TIFFReadGPSDirectory(t, readDirOffset), 1);

        unsigned char *pGpsVersion = nullptr;
        ASSERT_EQ(TIFFGetField(t, GPSTAG_VERSIONID, &pGpsVersion), 1);
        ASSERT_NE(pGpsVersion, nullptr);
        for (int i = 0; i < 4; i++)
        {
            EXPECT_EQ(pGpsVersion[i], gpsVersion[i]) << "index " << i;
        }

        ASSERT_EQ(TIFFGetField(t, GPSTAG_LATITUDEREF, &pAscii), 1);
        EXPECT_EQ(strncmp("N", pAscii, 1), 0);

        /* Latitude is 3 rationals, read as float or double depending on
         * the Rational2Double interface. */
        ASSERT_EQ(TIFFGetField(t, GPSTAG_LATITUDE, &pVoidArray), 1);
        readGpsTriple(pVoidArray, isRational2Double, doubleArray);
        for (int i = 0; i < 3; i++)
        {
            dblDiffLimit = kRationalEps * gps1[i];
            EXPECT_LE(fabs(doubleArray[i] - gps1[i]), fabs(dblDiffLimit))
                << "Latitude index " << i;
        }

        ASSERT_EQ(TIFFGetField(t, GPSTAG_LONGITUDEREF, &pAscii), 1);
        EXPECT_EQ(strncmp("W", pAscii, 1), 0);
        ASSERT_EQ(TIFFGetField(t, GPSTAG_LONGITUDE, &pVoidArray), 1);
        readGpsTriple(pVoidArray, isRational2Double, doubleArray);
        for (int i = 0; i < 3; i++)
        {
            dblDiffLimit = kRationalEps * gps2[i];
            EXPECT_LE(fabs(doubleArray[i] - gps2[i]), fabs(dblDiffLimit))
                << "Longitude index " << i;
        }

        ASSERT_EQ(TIFFGetField(t, GPSTAG_ALTITUDE, &dblUnion.dbl), 1);
        auxDouble = isRational2Double ? dblUnion.dbl : (double)dblUnion.flt1;
        dblDiffLimit = kRationalEps * gpsAltitude;
        EXPECT_LE(fabs(auxDouble - gpsAltitude), fabs(dblDiffLimit));

        ASSERT_EQ(TIFFGetField(t, GPSTAG_TIMESTAMP, &pVoidArray), 1);
        readGpsTriple(pVoidArray, isRational2Double, doubleArray);
        for (int i = 0; i < 3; i++)
        {
            dblDiffLimit = kRationalEps * gpsTime[i];
            EXPECT_LE(fabs(doubleArray[i] - gpsTime[i]), fabs(dblDiffLimit))
                << "TimeStamp index " << i;
        }

        ASSERT_EQ(TIFFGetField(t, GPSTAG_IMGDIRECTION, &dblUnion.dbl), 1);
        auxDouble = isRational2Double ? dblUnion.dbl : (double)dblUnion.flt1;
        dblDiffLimit = kRationalEps * gpsDirection;
        EXPECT_LE(fabs(auxDouble - gpsDirection), fabs(dblDiffLimit));

        short auxShort = 0;
        ASSERT_EQ(TIFFGetField(t, GPSTAG_DIFFERENTIAL, &auxShort), 1);
        EXPECT_EQ(auxShort, shortW_[5]);

        ASSERT_EQ(TIFFGetField(t, GPSTAG_GPSHPOSITIONINGERROR, &dblUnion.dbl),
                  1);
        auxDouble = isRational2Double ? dblUnion.dbl : (double)dblUnion.flt1;
        auxFloat = (float)kGpsHPositioningErrorVal;
        dblDiffLimit = kRationalEps * (double)auxFloat;
        EXPECT_LE(fabs(auxDouble - (double)auxFloat), fabs(dblDiffLimit));

        /* EXIF directory, reached from the main directory again. */
        ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_EXIFIFD, &readDirOffset), 1);
        ASSERT_EQ(TIFFReadEXIFDirectory(t, readDirOffset), 1);
        ASSERT_EQ(TIFFGetField(t, EXIFTAG_EXIFVERSION, &pAscii), 1);
        ASSERT_NO_FATAL_FAILURE(readExifTags(t, exifVersion));
    }

    /* The old interface reads a 3-rational array as floats, the
     * Rational2Double interface as doubles. */
    static void readGpsTriple(const void *src, bool isRational2Double,
                              double out[3])
    {
        if (!isRational2Double)
        {
            float f3[3];
            memcpy(f3, src, 3 * sizeof(float));
            for (int i = 0; i < 3; i++)
            {
                out[i] = (double)f3[i];
            }
        }
        else
        {
            memcpy(out, src, 3 * sizeof(double));
        }
    }

    /* The EXIF field-table walk of custom_dir_EXIF_231.c, writing side. */
    void writeExifTags(TIFF *t)
    {
        const TIFFFieldArray *fields = _TIFFGetExifFields();
        const int32_t nTags = (int32_t)fields->count;
        for (int32_t i = 0; i < nTags; i++)
        {
            bool deferredSetField = false;
            const TIFFField &f = fields->fields[i];
            const uint32_t tTag = f.field_tag;
            const short tWriteCount = f.field_writecount;
            const TIFFSetGetFieldType tSetFieldType = f.set_get_field_type;
            void *pVoid = nullptr;
            SCOPED_TRACE(f.field_name ? f.field_name : "(unnamed)");

            switch (tSetFieldType)
            {
                case TIFF_SETGET_ASCII:
                {
                    int32_t n;
                    if (tWriteCount > 0)
                    {
                        n = tWriteCount - 1;
                    }
                    else
                    {
                        n = (int32_t)text_[i].size() - 1;
                    }
                    char buf[2000];
                    strncpy(buf, text_[i].c_str(), (size_t)n);
                    buf[n] = 0;
                    ASSERT_EQ(TIFFSetField(t, tTag, buf), 1);
                    break;
                }
                case TIFF_SETGET_UINT8:
                case TIFF_SETGET_UINT16:
                case TIFF_SETGET_UINT32:
                case TIFF_SETGET_IFD8:
                case TIFF_SETGET_INT:
                    ASSERT_EQ(TIFFSetField(t, tTag, int32W_[i]), 1);
                    break;
                case TIFF_SETGET_SINT8:
                case TIFF_SETGET_SINT16:
                case TIFF_SETGET_SINT32:
                    ASSERT_EQ(TIFFSetField(t, tTag, -1.0 * int32W_[i]), 1);
                    break;
                case TIFF_SETGET_FLOAT:
                case TIFF_SETGET_DOUBLE:
                    if (tWriteCount == 1)
                    {
                        ASSERT_EQ(TIFFSetField(t, tTag, doubleW_[i]), 1);
                    }
                    else
                    {
                        ADD_FAILURE() << "writecount for set_get_field_type "
                                      << tSetFieldType << " should be 1";
                    }
                    break;
                case TIFF_SETGET_C0_FLOAT:
                case TIFF_SETGET_C0_DOUBLE:
                case TIFF_SETGET_C16_FLOAT:
                case TIFF_SETGET_C16_DOUBLE:
                case TIFF_SETGET_C32_FLOAT:
                case TIFF_SETGET_C32_DOUBLE:
                    ASSERT_NE(tWriteCount, 1);
                    if (tSetFieldType == TIFF_SETGET_C0_FLOAT ||
                        tSetFieldType == TIFF_SETGET_C16_FLOAT ||
                        tSetFieldType == TIFF_SETGET_C32_FLOAT)
                    {
                        pVoid = &floatW_[i];
                    }
                    else
                    {
                        pVoid = &doubleW_[i];
                    }
                    if (tWriteCount > 1)
                    {
                        ASSERT_EQ(TIFFSetField(t, tTag, pVoid), 1);
                    }
                    else
                    {
                        ASSERT_EQ(
                            TIFFSetField(t, tTag, kVariableArraySize, pVoid),
                            1);
                    }
                    break;
                case TIFF_SETGET_C0_UINT8:
                case TIFF_SETGET_C0_SINT8:
                case TIFF_SETGET_C16_UINT8:
                case TIFF_SETGET_C16_SINT8:
                case TIFF_SETGET_C32_UINT8:
                case TIFF_SETGET_C32_SINT8:
                    pVoid = &charW_[i];
                    deferredSetField = true;
                    break;
                case TIFF_SETGET_C0_UINT16:
                case TIFF_SETGET_C0_SINT16:
                case TIFF_SETGET_C16_UINT16:
                case TIFF_SETGET_C16_SINT16:
                case TIFF_SETGET_C32_UINT16:
                case TIFF_SETGET_C32_SINT16:
                    pVoid = &shortW_[i];
                    deferredSetField = true;
                    break;
                case TIFF_SETGET_C0_UINT32:
                case TIFF_SETGET_C0_SINT32:
                case TIFF_SETGET_C16_UINT32:
                case TIFF_SETGET_C16_SINT32:
                case TIFF_SETGET_C32_UINT32:
                case TIFF_SETGET_C32_SINT32:
                    pVoid = &int32W_[i];
                    deferredSetField = true;
                    break;
                default:
                    /* Not applicable for the EXIF table. */
                    break;
            }

            if (deferredSetField)
            {
                ASSERT_NE(tWriteCount, 1);
                if (tWriteCount > 1)
                {
                    ASSERT_EQ(TIFFSetField(t, tTag, pVoid), 1);
                }
                else
                {
                    ASSERT_EQ(TIFFSetField(t, tTag, kVariableArraySize, pVoid),
                              1);
                }
            }
        }
    }

    /* The EXIF field-table walk, reading side. */
    void readExifTags(TIFF *t, const unsigned char exifVersion[4])
    {
        const TIFFFieldArray *fields = _TIFFGetExifFields();
        const int32_t nTags = (int32_t)fields->count;

        /* The EXIF table has its own Rational2Double marker. */
        const TIFFField *fip = TIFFFindField(t, EXIFTAG_EXPOSURETIME, TIFF_ANY);
        ASSERT_NE(fip, nullptr);
        const bool isRational2Double =
            fip->set_get_field_type != TIFF_SETGET_DOUBLE;

        union
        {
            int32_t Int32;
            short Short1;
        } unionInt32;
        union
        {
            double dbl;
            float flt1;
        } dblUnion;
        void *pVoidArray = nullptr;
        char *pAscii = nullptr;
        char charArray[2000];
        short shortArray[2 * kNSize];
        int32_t int32Array[2 * kNSize];
        float floatArray[2 * kNSize];
        double doubleArray[2 * kNSize];
        double dblDiffLimit;

        for (int32_t i = 0; i < nTags; i++)
        {
            bool deferredGetField = false;
            const TIFFField &f = fields->fields[i];
            const uint32_t tTag = f.field_tag;
            const TIFFDataType tType = f.field_type;
            const short tWriteCount = f.field_writecount;
            const TIFFSetGetFieldType tSetFieldType = f.set_get_field_type;
            SCOPED_TRACE(f.field_name ? f.field_name : "(unnamed)");

            switch (tSetFieldType)
            {
                case TIFF_SETGET_ASCII:
                {
                    ASSERT_EQ(TIFFGetField(t, tTag, &pAscii), 1);
                    strncpy(charArray, pAscii, sizeof(charArray) - 1u);
                    charArray[sizeof(charArray) - 1u] = '\0';
                    int32_t n;
                    if (tWriteCount > 0)
                    {
                        n = tWriteCount - 1;
                    }
                    else
                    {
                        n = (int32_t)strlen(charArray);
                    }
                    EXPECT_EQ(strncmp(charArray, text_[i].c_str(), (size_t)n),
                              0)
                        << "read \"" << charArray << "\", set \"" << text_[i]
                        << "\"";
                    break;
                }
                case TIFF_SETGET_UINT8:
                case TIFF_SETGET_SINT8:
                {
                    char v = 0;
                    ASSERT_EQ(TIFFGetField(t, tTag, &v), 1);
                    EXPECT_EQ((int32_t)v, (char)int32W_[i]);
                    break;
                }
                case TIFF_SETGET_UINT16:
                case TIFF_SETGET_SINT16:
                {
                    short v = 0;
                    ASSERT_EQ(TIFFGetField(t, tTag, &v), 1);
                    EXPECT_EQ((int32_t)v, (short)int32W_[i]);
                    break;
                }
                case TIFF_SETGET_UINT32:
                case TIFF_SETGET_SINT32:
                case TIFF_SETGET_IFD8:
                case TIFF_SETGET_INT:
                {
                    uint32_t v = 0;
                    ASSERT_EQ(TIFFGetField(t, tTag, &v), 1);
                    EXPECT_EQ((int32_t)v, int32W_[i]);
                    break;
                }
                case TIFF_SETGET_FLOAT:
                {
                    float v = 0.0f;
                    ASSERT_EQ(TIFFGetField(t, tTag, &v), 1);
                    if (tType == TIFF_RATIONAL || tType == TIFF_SRATIONAL)
                    {
                        dblDiffLimit = kRationalEps * doubleW_[i];
                    }
                    else
                    {
                        dblDiffLimit = 1e-6;
                    }
                    if (fabs((double)v - doubleW_[i]) > fabs(dblDiffLimit))
                    {
                        EXPECT_TRUE(tTag == EXIFTAG_SUBJECTDISTANCE &&
                                    TIFF_FLOAT_EQ(v, -1.0f))
                            << "read " << v << ", set " << doubleW_[i];
                    }
                    break;
                }
                case TIFF_SETGET_DOUBLE:
                {
                    /* TIFF_SETGET_DOUBLE is used for TIFF_RATIONAL, but
                     * without Rational2Double those read as FLOAT; only
                     * genuine TIFF_DOUBLE tags read as double. */
                    ASSERT_EQ(TIFFGetField(t, tTag, &dblUnion.dbl), 1);
                    double v;
                    if (tType == TIFF_RATIONAL || tType == TIFF_SRATIONAL)
                    {
                        v = isRational2Double ? dblUnion.dbl
                                              : (double)dblUnion.flt1;
                    }
                    else
                    {
                        v = dblUnion.dbl;
                    }
                    if (tType == TIFF_RATIONAL || tType == TIFF_SRATIONAL)
                    {
                        dblDiffLimit = kRationalEps * doubleW_[i];
                    }
                    else
                    {
                        dblDiffLimit = 1e-6;
                    }
                    if (fabs(v - doubleW_[i]) > fabs(dblDiffLimit))
                    {
                        EXPECT_TRUE(tTag == EXIFTAG_SUBJECTDISTANCE &&
                                    TIFF_DOUBLE_EQ(v, -1.0))
                            << "read " << v << ", set " << doubleW_[i];
                    }
                    break;
                }
                case TIFF_SETGET_C0_FLOAT:
                case TIFF_SETGET_C0_DOUBLE:
                case TIFF_SETGET_C16_FLOAT:
                case TIFF_SETGET_C16_DOUBLE:
                case TIFF_SETGET_C32_FLOAT:
                case TIFF_SETGET_C32_DOUBLE:
                {
                    ASSERT_NE(tWriteCount, 1);
                    int32_t n;
                    if (tWriteCount > 1)
                    {
                        ASSERT_EQ(TIFFGetField(t, tTag, &pVoidArray), 1);
                        n = tWriteCount;
                    }
                    else
                    {
                        ASSERT_EQ(
                            TIFFGetField(t, tTag, &unionInt32, &pVoidArray), 1);
                        n = unionInt32.Short1;
                    }
                    if (tSetFieldType == TIFF_SETGET_C0_FLOAT ||
                        tSetFieldType == TIFF_SETGET_C16_FLOAT ||
                        tSetFieldType == TIFF_SETGET_C32_FLOAT)
                    {
                        memcpy(&floatArray, pVoidArray,
                               (size_t)n * sizeof(floatArray[0]));
                        if (tType == TIFF_RATIONAL || tType == TIFF_SRATIONAL)
                        {
                            dblDiffLimit = kRationalEps * doubleW_[i];
                        }
                        else
                        {
                            dblDiffLimit = 1e-6;
                        }
                        for (int32_t j = 0; j < n; j++)
                        {
                            EXPECT_LE(fabs((double)floatArray[j] -
                                           (double)floatW_[i + j]),
                                      fabs(dblDiffLimit))
                                << "index " << j;
                        }
                    }
                    else
                    {
                        memcpy(&doubleArray, pVoidArray,
                               (size_t)n * sizeof(doubleArray[0]));
                        if (tType == TIFF_RATIONAL || tType == TIFF_SRATIONAL)
                        {
                            dblDiffLimit = kRationalEps * doubleW_[i];
                        }
                        else
                        {
                            dblDiffLimit = 1e-6;
                        }
                        for (int32_t j = 0; j < n; j++)
                        {
                            EXPECT_LE(fabs(doubleArray[j] - doubleW_[i + j]),
                                      fabs(dblDiffLimit))
                                << "index " << j;
                        }
                    }
                    break;
                }
                case TIFF_SETGET_C0_UINT8:
                case TIFF_SETGET_C0_SINT8:
                case TIFF_SETGET_C16_UINT8:
                case TIFF_SETGET_C16_SINT8:
                case TIFF_SETGET_C32_UINT8:
                case TIFF_SETGET_C32_SINT8:
                case TIFF_SETGET_C0_UINT16:
                case TIFF_SETGET_C0_SINT16:
                case TIFF_SETGET_C16_UINT16:
                case TIFF_SETGET_C16_SINT16:
                case TIFF_SETGET_C32_UINT16:
                case TIFF_SETGET_C32_SINT16:
                case TIFF_SETGET_C0_UINT32:
                case TIFF_SETGET_C0_SINT32:
                case TIFF_SETGET_C16_UINT32:
                case TIFF_SETGET_C16_SINT32:
                case TIFF_SETGET_C32_UINT32:
                case TIFF_SETGET_C32_SINT32:
                    deferredGetField = true;
                    break;
                default:
                    /* Not applicable for this walk. */
                    break;
            }

            if (deferredGetField)
            {
                ASSERT_NE(tWriteCount, 1);
                int32_t n;
                if (tWriteCount > 1)
                {
                    ASSERT_EQ(TIFFGetField(t, tTag, &pVoidArray), 1);
                    n = tWriteCount;
                }
                else
                {
                    ASSERT_EQ(TIFFGetField(t, tTag, &unionInt32, &pVoidArray),
                              1);
                    n = unionInt32.Short1;
                }
                if (tSetFieldType == TIFF_SETGET_C0_UINT8 ||
                    tSetFieldType == TIFF_SETGET_C0_SINT8 ||
                    tSetFieldType == TIFF_SETGET_C16_UINT8 ||
                    tSetFieldType == TIFF_SETGET_C16_SINT8 ||
                    tSetFieldType == TIFF_SETGET_C32_UINT8 ||
                    tSetFieldType == TIFF_SETGET_C32_SINT8)
                {
                    memcpy(&charArray, pVoidArray,
                           (size_t)n * sizeof(charArray[0]));
                    for (int32_t j = 0; j < n; j++)
                    {
                        /* ExifVersion was rewritten with its valid value
                         * after the walk. */
                        const char expected = tTag == EXIFTAG_EXIFVERSION
                                                  ? (char)exifVersion[j]
                                                  : charW_[i + j];
                        EXPECT_EQ(charArray[j], expected) << "index " << j;
                    }
                }
                else if (tSetFieldType == TIFF_SETGET_C0_UINT16 ||
                         tSetFieldType == TIFF_SETGET_C0_SINT16 ||
                         tSetFieldType == TIFF_SETGET_C16_UINT16 ||
                         tSetFieldType == TIFF_SETGET_C16_SINT16 ||
                         tSetFieldType == TIFF_SETGET_C32_UINT16 ||
                         tSetFieldType == TIFF_SETGET_C32_SINT16)
                {
                    memcpy(&shortArray, pVoidArray,
                           (size_t)n * sizeof(shortArray[0]));
                    for (int32_t j = 0; j < n; j++)
                    {
                        EXPECT_EQ(shortArray[j], shortW_[i + j])
                            << "index " << j;
                    }
                }
                else
                {
                    memcpy(&int32Array, pVoidArray,
                           (size_t)n * sizeof(int32Array[0]));
                    for (int32_t j = 0; j < n; j++)
                    {
                        EXPECT_EQ(int32Array[j], int32W_[i + j])
                            << "index " << j;
                    }
                }
            }
        }
    }

    std::vector<std::string> text_;
    char charW_[kNSize];
    short shortW_[kNSize];
    int32_t int32W_[kNSize];
    float floatW_[kNSize];
    double doubleW_[kNSize];
    MemoryTiff mem_;
    ErrorCapture cap_;
};

TEST_F(Exif231Roundtrip, Classic) { run("w+"); }

TEST_F(Exif231Roundtrip, BigTiff) { run("w8"); }

/* ===================================================================== */
/* ported from test/rational_precision2double.c                          */
/* ===================================================================== */

/* Additional custom TIFF tags for testing of Rational2Double precision. */
constexpr uint32_t kTagRationalDouble = 60000;
constexpr uint32_t kTagSRationalDouble = 60001;
constexpr uint32_t kTagRationalC0Double = 60002;
constexpr uint32_t kTagSRationalC16Double = 60003;

const TIFFField kRationalFieldInfo[] = {
    {kTagRationalDouble, 1, 1, TIFF_RATIONAL, 0, TIFF_SETGET_DOUBLE,
     FIELD_CUSTOM, 0, 0, const_cast<char *>("Rational2Double_U_Double"),
     nullptr},
    {kTagSRationalDouble, 1, 1, TIFF_SRATIONAL, 0, TIFF_SETGET_DOUBLE,
     FIELD_CUSTOM, 0, 0, const_cast<char *>("Rational2Double_S_Double"),
     nullptr},
    {kTagRationalC0Double, 3, 3, TIFF_RATIONAL, 0, TIFF_SETGET_C0_DOUBLE,
     FIELD_CUSTOM, 0, 0, const_cast<char *>("Rational2Double_C0"), nullptr},
    {kTagSRationalC16Double, -1, -1, TIFF_SRATIONAL, 0, TIFF_SETGET_C16_DOUBLE,
     FIELD_CUSTOM, 0, 1, const_cast<char *>("Rational2Double_S_C16"), nullptr},
};

TIFFExtendProc g_rationalParent = nullptr;

void rationalFieldsExtender(TIFF *tif)
{
    if (!_TIFFMergeFields(tif, kRationalFieldInfo,
                          sizeof(kRationalFieldInfo) / sizeof(TIFFField)))
    {
        ADD_FAILURE() << "_TIFFMergeFields() failed";
    }
    if (g_rationalParent)
    {
        (*g_rationalParent)(tif);
    }
}

/*
 * The TIFFSetField()/TIFFGetField() interface for custom RATIONAL tags
 * when the internal precision is DOUBLE (Rational2Double): the external
 * float interface of already-defined tags is kept, while the four
 * extender tags above get genuine double precision.
 */
class RationalPrecision : public ::testing::Test
{
  protected:
    static constexpr int kNSize = 400;
    static constexpr int kVariableArraySize = 6;
    static constexpr uint16_t kSpp = 3;
    static constexpr double kPixarFovcotVal = 5.123456789123456789;
    static constexpr double kStonitsVal = 6.123456789123456789;
    static constexpr double kShadowScaleVal = 15.123456789123456789;
    static constexpr double kBestQualityScaleVal = 17.123456789123456789;
    static constexpr double kBaselineExposureVal = -3.14159265358979323846;

    void SetUp() override
    {
        for (int i = 0; i < kNSize; i++)
        {
            floatW_[i] = (float)((i + 1) * 133) / 3.3f;
        }
        for (int i = 0; i < kNSize; i++)
        {
            doubleW_[i] = (double)((i + 1) * 3689) / 4.5697;
        }
    }

    void run(const char *mode, bool allCustomTags)
    {
        const float floatN1[3] = {1.0f / 7.0f, 61.23456789012345f, 62.3f};
        const float resolutions[4] = {5.456789f, 6.666666f, 0.0033f,
                                      5.0f / 213.0f};
        unsigned char buf[kSpp] = {0, 127, 255};
        bool isRational2Double = false;

        {
            TiffPtr tif = adopt(mem_.open(mode, cap_.options()));
            ASSERT_NE(tif, nullptr);
            TIFF *t = tif.get();
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 1), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 1), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, kSpp), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1), 1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB), 1);

            /* Standard RATIONAL tags, writable with float or double but
             * read with float. */
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_XRESOLUTION, (double)resolutions[0]),
                1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_YRESOLUTION, (double)resolutions[1]),
                1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_XPOSITION, (double)resolutions[2]), 1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_YPOSITION, (double)resolutions[3]), 1);

            ASSERT_EQ(TIFFSetField(t, TIFFTAG_INKSET, 34), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_PIXAR_FOVCOT, kPixarFovcotVal),
                      1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_STONITS, kStonitsVal), 1);

            if (!allCustomTags)
            {
                /* One tag written with float precision, one with double. */
                ASSERT_EQ(TIFFSetField(t, TIFFTAG_SHADOWSCALE,
                                       (double)(float)kShadowScaleVal),
                          1);
                ASSERT_EQ(TIFFSetField(t, TIFFTAG_BESTQUALITYSCALE,
                                       kBestQualityScaleVal),
                          1);
                ASSERT_EQ(TIFFSetField(t, TIFFTAG_BASELINEEXPOSURE,
                                       kBaselineExposureVal),
                          1);
                /* Variable and fixed RATIONAL float arrays. */
                ASSERT_EQ(TIFFSetField(t, TIFFTAG_DECODE, 3, floatN1), 1);
                ASSERT_EQ(TIFFSetField(t, TIFFTAG_BLACKLEVEL, 3, floatN1), 1);

                const TIFFField *fip =
                    TIFFFindField(t, TIFFTAG_BESTQUALITYSCALE, TIFF_ANY);
                ASSERT_NE(fip, nullptr);
                isRational2Double =
                    fip->set_get_field_type != TIFF_SETGET_DOUBLE;

                /* The extender tags carry genuine double precision, but
                 * only with the Rational2Double interface. */
                if (isRational2Double)
                {
                    ASSERT_EQ(
                        TIFFSetField(t, kTagRationalDouble, doubleW_[100]), 1);
                    /* A plain integer value. */
                    ASSERT_EQ(TIFFSetField(t, kTagSRationalDouble, -1.0), 1);
                    ASSERT_EQ(
                        TIFFSetField(t, kTagRationalC0Double, &doubleW_[110]),
                        1);
                    ASSERT_EQ(TIFFSetField(t, kTagSRationalC16Double, 2,
                                           &doubleW_[120]),
                              1);
                }
            }
            else
            {
                /* Write every custom RATIONAL/SRATIONAL tag of the main
                 * field table according to its set_get_field_type. */
                const TIFFFieldArray *fields = _TIFFGetFields();
                const int32_t nTags = (int32_t)fields->count;
                for (int32_t i = 0; i < nTags; i++)
                {
                    const TIFFField &f = fields->fields[i];
                    const uint32_t tTag = f.field_tag;
                    const TIFFDataType tType = f.field_type;
                    const short tWriteCount = f.field_writecount;
                    const TIFFSetGetFieldType tSetFieldType =
                        f.set_get_field_type;
                    if (!((tType == TIFF_RATIONAL || tType == TIFF_SRATIONAL) &&
                          f.field_bit == FIELD_CUSTOM))
                    {
                        continue;
                    }
                    SCOPED_TRACE(f.field_name ? f.field_name : "(unnamed)");

                    switch (tSetFieldType)
                    {
                        case TIFF_SETGET_FLOAT:
                        case TIFF_SETGET_DOUBLE:
                            ASSERT_EQ(tWriteCount, 1);
                            ASSERT_EQ(TIFFSetField(t, tTag, doubleW_[i]), 1);
                            break;
                        case TIFF_SETGET_C0_FLOAT:
                        case TIFF_SETGET_C0_DOUBLE:
                        case TIFF_SETGET_C16_FLOAT:
                        case TIFF_SETGET_C16_DOUBLE:
                        case TIFF_SETGET_C32_FLOAT:
                        case TIFF_SETGET_C32_DOUBLE:
                        {
                            ASSERT_NE(tWriteCount, 1);
                            void *pVoid;
                            if (tSetFieldType == TIFF_SETGET_C0_FLOAT ||
                                tSetFieldType == TIFF_SETGET_C16_FLOAT ||
                                tSetFieldType == TIFF_SETGET_C32_FLOAT)
                            {
                                pVoid = &floatW_[i];
                            }
                            else
                            {
                                pVoid = &doubleW_[i];
                            }
                            if (tWriteCount > 1)
                            {
                                ASSERT_EQ(TIFFSetField(t, tTag, pVoid), 1);
                            }
                            else
                            {
                                ASSERT_EQ(TIFFSetField(t, tTag,
                                                       kVariableArraySize,
                                                       pVoid),
                                          1);
                            }
                            break;
                        }
                        default:
                            /* Not applicable for this walk. */
                            break;
                    }
                }
            }

            ASSERT_GE(TIFFWriteScanline(t, buf, 0, 0), 0);
            ASSERT_EQ(TIFFWriteDirectory(t), 1);
        }

        /* Reading. */
        TiffPtr tif = adopt(mem_.open("r", cap_.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();

        union
        {
            double dbl;
            float flt1;
        } dblUnion;
        float auxFloat = 0.0f;
        double auxDouble = 0.0;
        uint16_t auxUint16 = 0;
        uint32_t auxUint32 = 0;
        uint16_t count16 = 0;
        void *pVoidArray = nullptr;
        float floatArray[2 * kNSize];
        double doubleArray[2 * kNSize];
        double dblDiffLimit = kRationalEps;

        ASSERT_EQ(TIFFGetField(t, TIFFTAG_IMAGEWIDTH, &auxUint32), 1);
        EXPECT_EQ(auxUint32, 1u);
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_IMAGELENGTH, &auxUint32), 1);
        EXPECT_EQ(auxUint32, 1u);

        ASSERT_EQ(TIFFGetField(t, TIFFTAG_XRESOLUTION, &auxFloat), 1);
        EXPECT_LE(fabs((double)auxFloat - (double)resolutions[0]),
                  dblDiffLimit);
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_YRESOLUTION, &auxFloat), 1);
        EXPECT_LE(fabs((double)auxFloat - (double)resolutions[1]),
                  dblDiffLimit);
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_XPOSITION, &auxFloat), 1);
        EXPECT_LE(fabs((double)auxFloat - (double)resolutions[2]),
                  dblDiffLimit);
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_YPOSITION, &auxFloat), 1);
        EXPECT_LE(fabs((double)auxFloat - (double)resolutions[3]),
                  dblDiffLimit);

        ASSERT_EQ(TIFFGetField(t, TIFFTAG_INKSET, &auxUint16), 1);
        EXPECT_EQ(auxUint16, 34);
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_PIXAR_FOVCOT, &auxFloat), 1);
        EXPECT_TRUE(TIFF_FLOAT_EQ(auxFloat, (float)kPixarFovcotVal));
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_STONITS, &auxDouble), 1);
        EXPECT_TRUE(TIFF_DOUBLE_EQ(auxDouble, kStonitsVal));

        const TIFFField *fip =
            TIFFFindField(t, TIFFTAG_BESTQUALITYSCALE, TIFF_ANY);
        ASSERT_NE(fip, nullptr);
        isRational2Double = fip->set_get_field_type != TIFF_SETGET_DOUBLE;

        if (!allCustomTags)
        {
            /* The float member of the union must hold the value; reading
             * as double must NOT be the nearly-equal value, because the
             * tag's external interface stayed float. */
            dblUnion.dbl = 0;
            ASSERT_EQ(TIFFGetField(t, TIFFTAG_BESTQUALITYSCALE, &dblUnion.dbl),
                      1);
            dblDiffLimit = kRationalEps * kBestQualityScaleVal;
            {
                const double dblDiff = dblUnion.dbl - kBestQualityScaleVal;
                const float fltDiff =
                    dblUnion.flt1 - (float)kBestQualityScaleVal;
                EXPECT_TRUE(fabs(dblDiff) > fabs(dblDiffLimit) &&
                            !(fabs((double)fltDiff) > fabs(dblDiffLimit)))
                    << "BestQualityScale float/double interface changed: "
                    << "float read " << dblUnion.flt1 << ", double read "
                    << dblUnion.dbl;
            }

            /* The same for a signed rational. */
            dblUnion.dbl = 0;
            ASSERT_EQ(TIFFGetField(t, TIFFTAG_BASELINEEXPOSURE, &dblUnion.dbl),
                      1);
            dblDiffLimit = kRationalEps * kBaselineExposureVal;
            {
                const double dblDiff = dblUnion.dbl - kBaselineExposureVal;
                const float fltDiff =
                    dblUnion.flt1 - (float)kBaselineExposureVal;
                EXPECT_TRUE(fabs(dblDiff) > fabs(dblDiffLimit) &&
                            !(fabs((double)fltDiff) > fabs(dblDiffLimit)))
                    << "BaselineExposure float/double interface changed: "
                    << "float read " << dblUnion.flt1 << ", double read "
                    << dblUnion.dbl;
            }

            ASSERT_EQ(TIFFGetField(t, TIFFTAG_DECODE, &count16, &pVoidArray),
                      1);
            memcpy(&floatArray, pVoidArray, count16 * sizeof(floatArray[0]));
            for (int i = 0; i < count16; i++)
            {
                dblDiffLimit = kRationalEps * (double)floatN1[i];
                EXPECT_LE(fabs((double)floatArray[i] - (double)floatN1[i]),
                          fabs(dblDiffLimit))
                    << "Decode index " << i;
            }

            ASSERT_EQ(
                TIFFGetField(t, TIFFTAG_BLACKLEVEL, &count16, &pVoidArray), 1);
            memcpy(&floatArray, pVoidArray, count16 * sizeof(floatArray[0]));
            for (int i = 0; i < count16; i++)
            {
                dblDiffLimit = kRationalEps * (double)floatN1[i];
                EXPECT_LE(fabs((double)floatArray[i] - (double)floatN1[i]),
                          fabs(dblDiffLimit))
                    << "BlackLevel index " << i;
            }

            /* The extender tags read back with nearly double precision. */
            if (isRational2Double)
            {
                dblUnion.dbl = 0;
                ASSERT_EQ(TIFFGetField(t, kTagRationalDouble, &dblUnion.dbl),
                          1);
                dblDiffLimit = kRationalEps * doubleW_[100];
                EXPECT_LE(fabs(dblUnion.dbl - doubleW_[100]),
                          fabs(dblDiffLimit));

                dblUnion.dbl = 0;
                ASSERT_EQ(TIFFGetField(t, kTagSRationalDouble, &dblUnion.dbl),
                          1);
                dblDiffLimit = kRationalEps * -1.0;
                EXPECT_LE(fabs(dblUnion.dbl - -1.0), fabs(dblDiffLimit));

                count16 = 3; /* fixed array length */
                ASSERT_EQ(TIFFGetField(t, kTagRationalC0Double, &pVoidArray),
                          1);
                memcpy(&doubleArray, pVoidArray,
                       count16 * sizeof(doubleArray[0]));
                for (int i = 0; i < count16; i++)
                {
                    dblDiffLimit = kRationalEps * doubleW_[110 + i];
                    EXPECT_LE(fabs(doubleArray[i] - doubleW_[110 + i]),
                              fabs(dblDiffLimit))
                        << "Rational2Double_C0 index " << i;
                }

                ASSERT_EQ(TIFFGetField(t, kTagSRationalC16Double, &count16,
                                       &pVoidArray),
                          1);
                memcpy(&doubleArray, pVoidArray,
                       count16 * sizeof(doubleArray[0]));
                for (int i = 0; i < count16; i++)
                {
                    dblDiffLimit = kRationalEps * doubleW_[120 + i];
                    EXPECT_LE(fabs(doubleArray[i] - doubleW_[120 + i]),
                              fabs(dblDiffLimit))
                        << "Rational2Double_S_C16 index " << i;
                }
            }
        }
        else
        {
            /* Read back every custom RATIONAL/SRATIONAL tag of the main
             * field table. */
            union
            {
                int32_t Int32;
                short Short1;
            } int32Union;
            const TIFFFieldArray *fields = _TIFFGetFields();
            const int32_t nTags = (int32_t)fields->count;
            for (int32_t i = 0; i < nTags; i++)
            {
                const TIFFField &f = fields->fields[i];
                const uint32_t tTag = f.field_tag;
                const TIFFDataType tType = f.field_type;
                const short tWriteCount = f.field_writecount;
                const TIFFSetGetFieldType tSetFieldType = f.set_get_field_type;
                if (!((tType == TIFF_RATIONAL || tType == TIFF_SRATIONAL) &&
                      f.field_bit == FIELD_CUSTOM))
                {
                    continue;
                }
                SCOPED_TRACE(f.field_name ? f.field_name : "(unnamed)");
                dblUnion.dbl = 0;

                switch (tSetFieldType)
                {
                    case TIFF_SETGET_FLOAT:
                        ASSERT_EQ(TIFFGetField(t, tTag, &auxFloat), 1);
                        dblDiffLimit = kRationalEps * doubleW_[i];
                        if (fabs((double)auxFloat - doubleW_[i]) >
                            fabs(dblDiffLimit))
                        {
                            EXPECT_TRUE(tTag == EXIFTAG_SUBJECTDISTANCE &&
                                        TIFF_FLOAT_EQ(auxFloat, -1.0f))
                                << "read " << auxFloat << ", set "
                                << doubleW_[i];
                        }
                        break;
                    case TIFF_SETGET_DOUBLE:
                        ASSERT_EQ(TIFFGetField(t, tTag, &dblUnion.dbl), 1);
                        auxDouble = isRational2Double ? dblUnion.dbl
                                                      : (double)dblUnion.flt1;
                        dblDiffLimit = kRationalEps * doubleW_[i];
                        if (fabs(auxDouble - doubleW_[i]) > fabs(dblDiffLimit))
                        {
                            EXPECT_TRUE(tTag == EXIFTAG_SUBJECTDISTANCE &&
                                        TIFF_DOUBLE_EQ(auxDouble, -1.0))
                                << "read " << auxDouble << ", set "
                                << doubleW_[i];
                        }
                        break;
                    case TIFF_SETGET_C0_FLOAT:
                    case TIFF_SETGET_C0_DOUBLE:
                    case TIFF_SETGET_C16_FLOAT:
                    case TIFF_SETGET_C16_DOUBLE:
                    case TIFF_SETGET_C32_FLOAT:
                    case TIFF_SETGET_C32_DOUBLE:
                    {
                        ASSERT_NE(tWriteCount, 1);
                        int32_t n;
                        if (tWriteCount > 1)
                        {
                            ASSERT_EQ(TIFFGetField(t, tTag, &pVoidArray), 1);
                            n = tWriteCount;
                        }
                        else
                        {
                            ASSERT_EQ(
                                TIFFGetField(t, tTag, &int32Union, &pVoidArray),
                                1);
                            n = int32Union.Short1;
                        }
                        dblDiffLimit = kRationalEps * doubleW_[i];
                        if (tSetFieldType == TIFF_SETGET_C0_FLOAT ||
                            tSetFieldType == TIFF_SETGET_C16_FLOAT ||
                            tSetFieldType == TIFF_SETGET_C32_FLOAT)
                        {
                            memcpy(&floatArray, pVoidArray,
                                   (size_t)n * sizeof(floatArray[0]));
                            for (int32_t j = 0; j < n; j++)
                            {
                                EXPECT_LE(fabs((double)floatArray[j] -
                                               (double)floatW_[i + j]),
                                          fabs(dblDiffLimit))
                                    << "index " << j;
                            }
                        }
                        else
                        {
                            memcpy(&doubleArray, pVoidArray,
                                   (size_t)n * sizeof(doubleArray[0]));
                            for (int32_t j = 0; j < n; j++)
                            {
                                EXPECT_LE(
                                    fabs(doubleArray[j] - doubleW_[i + j]),
                                    fabs(dblDiffLimit))
                                    << "index " << j;
                            }
                        }
                        break;
                    }
                    default:
                        /* Not applicable for this walk. */
                        break;
                }
            }
        }
    }

    float floatW_[kNSize];
    double doubleW_[kNSize];
    MemoryTiff mem_;
    ErrorCapture cap_;
};

TEST_F(RationalPrecision, ClassicStandardTags)
{
    ExtenderGuard guard(rationalFieldsExtender, &g_rationalParent);
    run("w+", false);
}

TEST_F(RationalPrecision, BigTiffStandardTags)
{
    ExtenderGuard guard(rationalFieldsExtender, &g_rationalParent);
    run("w8", false);
}

TEST_F(RationalPrecision, ClassicAllCustomRationalTags)
{
    ExtenderGuard guard(rationalFieldsExtender, &g_rationalParent);
    run("w+", true);
}

TEST_F(RationalPrecision, BigTiffAllCustomRationalTags)
{
    ExtenderGuard guard(rationalFieldsExtender, &g_rationalParent);
    run("w8", true);
}

/* ===================================================================== */
/* Consistency of custom field definitions at registration               */
/* ===================================================================== */

/*
 * A custom definition whose set/get storage is narrower than its field type
 * is refused when it is merged: the value was stored at the set/get width
 * and written at the field type's width, a heap over-read (#1158).
 */
TEST(CustomFieldDefinition, StorageNarrowerThanTypeIsRefused)
{
    static const TIFFField kMisfit[] = {
        {65101, 1, 1, TIFF_LONG, 0, TIFF_SETGET_UINT16, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("Misfit"), nullptr},
    };
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif(mem.open("w", cap.options()), &TIFFClose);
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(_TIFFMergeFields(tif.get(), kMisfit, 1), 0);
    EXPECT_TRUE(cap.errorsContain(
        "Definition of tag 65101 (\"Misfit\") stores 2-byte values, but its "
        "field type 4 has 4-byte values"));
    EXPECT_EQ(TIFFFindField(tif.get(), 65101, TIFF_ANY), nullptr);
}

/*
 * A custom definition with an array (C0) set/get type and a fixed write count
 * of one is refused: the directory reader passed its value as an array,
 * which TIFFSetField() read as a single double (#1157).
 */
TEST(CustomFieldDefinition, ArraySetGetWithCountOneIsRefused)
{
    static const TIFFField kFixedOne[] = {
        {65103, 1, 1, TIFF_RATIONAL, 0, TIFF_SETGET_C0_FLOAT, FIELD_CUSTOM, 1,
         0, const_cast<char *>("FixedOneRat"), nullptr},
    };
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif(mem.open("w", cap.options()), &TIFFClose);
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(_TIFFMergeFields(tif.get(), kFixedOne, 1), 0);
    EXPECT_TRUE(cap.errorsContain("Definition of tag 65103 (\"FixedOneRat\") "
                                  "has an array set/get type but a write "
                                  "count of one"));
    EXPECT_EQ(TIFFFindField(tif.get(), 65103, TIFF_ANY), nullptr);
}

/*
 * TIFF_SETGET_OTHER names a value with dedicated handling, which a custom
 * field does not have: the setter stored it at one byte, and the writer
 * read a TIFF_LONG value at four.
 */
TEST(CustomFieldDefinition, SetGetOtherIsRefused)
{
    static const TIFFField kOther[] = {
        {65104, 1, 1, TIFF_LONG, 0, TIFF_SETGET_OTHER, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("OtherLong"), nullptr},
    };
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif(mem.open("w", cap.options()), &TIFFClose);
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(_TIFFMergeFields(tif.get(), kOther, 1), 0);
    EXPECT_TRUE(cap.errorsContain("Definition of tag 65104 (\"OtherLong\") "
                                  "has set/get type OTHER"));
    EXPECT_EQ(TIFFFindField(tif.get(), 65104, TIFF_ANY), nullptr);
}

/*
 * A C0 array passes no count, so its fixed read and write counts must be
 * equal: with three to read and two to write, the tag was written with two
 * values and dropped when the file was read back with the same definition.
 */
TEST(CustomFieldDefinition, ArrayWithDifferentCountsIsRefused)
{
    static const TIFFField kCounts[] = {
        {65105, 3, 2, TIFF_SHORT, 0, TIFF_SETGET_C0_UINT16, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("ThreeTwo"), nullptr},
    };
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif(mem.open("w", cap.options()), &TIFFClose);
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(_TIFFMergeFields(tif.get(), kCounts, 1), 0);
    EXPECT_TRUE(cap.errorsContain(
        "Definition of tag 65105 (\"ThreeTwo\") has an array set/get type "
        "but different read and write counts (3 and 2)"));
    EXPECT_EQ(TIFFFindField(tif.get(), 65105, TIFF_ANY), nullptr);
}

/*
 * Only definitions the merge installs are checked: an inconsistent
 * definition of a tag that is already registered, or of a tag defined
 * earlier in the same set, is ignored as before, and the rest of the set is
 * installed.
 */
TEST(CustomFieldDefinition, IgnoredDuplicatesAreNotChecked)
{
    static const TIFFField kFirst[] = {
        {65130, 1, 1, TIFF_LONG, 0, TIFF_SETGET_UINT32, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("Registered"), nullptr},
    };
    static const TIFFField kSecond[] = {
        {65130, 1, 1, TIFF_LONG, 0, TIFF_SETGET_UINT16, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("RegisteredAgain"), nullptr},
        {65131, 1, 1, TIFF_LONG, 0, TIFF_SETGET_UINT32, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("New"), nullptr},
        {65132, 1, 1, TIFF_SHORT, 0, TIFF_SETGET_UINT16, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("InBatch"), nullptr},
        {65132, 1, 1, TIFF_SHORT, 0, TIFF_SETGET_UINT32, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("InBatchAgain"), nullptr},
    };
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif(mem.open("w", cap.options()), &TIFFClose);
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(_TIFFMergeFields(tif.get(), kFirst, 1), 1);
    EXPECT_EQ(_TIFFMergeFields(tif.get(), kSecond, 4), 4);
    EXPECT_TRUE(cap.errors().empty());

    const TIFFField *fip = TIFFFindField(tif.get(), 65130, TIFF_ANY);
    ASSERT_NE(fip, nullptr);
    EXPECT_STREQ(TIFFFieldName(fip), "Registered");
    EXPECT_NE(TIFFFindField(tif.get(), 65131, TIFF_ANY), nullptr);
    fip = TIFFFindField(tif.get(), 65132, TIFF_ANY);
    ASSERT_NE(fip, nullptr);
    EXPECT_STREQ(TIFFFieldName(fip), "InBatch");
    EXPECT_EQ(TIFFFieldWithName(tif.get(), "InBatchAgain"), nullptr);
}

/*
 * A merge of more than 512 definitions finds its duplicates with a hash
 * table on the heap rather than the stack. The first definition of a tag
 * still wins, ignored duplicates are still not checked, and an inconsistent
 * definition still refuses the whole set.
 */
TEST(CustomFieldDefinition, LargeMergeFindsDuplicates)
{
    constexpr uint32_t kUnique = 550;
    constexpr uint32_t kDups = 50;
    constexpr uint32_t kTotal = kUnique + kDups + 1;
    constexpr uint32_t kBase = 61000;
    constexpr uint32_t kRefusedBase = 62000;

    /* Declared before the handle, which points into them until closed. */
    std::vector<std::string> names;
    names.reserve(2 * kTotal);
    std::vector<TIFFField> batch;
    std::vector<TIFFField> refused;

    auto field = [&names](uint32_t tag, TIFFDataType type,
                          TIFFSetGetFieldType sg, const std::string &name)
    {
        names.push_back(name);
        return TIFFField{tag,
                         1,
                         1,
                         type,
                         0,
                         sg,
                         FIELD_CUSTOM,
                         1,
                         0,
                         const_cast<char *>(names.back().c_str()),
                         nullptr};
    };

    for (uint32_t i = 0; i < kUnique; i++)
    {
        batch.push_back(field(kBase + i, TIFF_LONG, TIFF_SETGET_UINT32,
                              "Big" + std::to_string(i)));
    }
    /* Inconsistent duplicates, spread over the set: refused if checked. */
    for (uint32_t k = 0; k < kDups; k++)
    {
        batch.push_back(field(kBase + k * 11, TIFF_LONG, TIFF_SETGET_UINT16,
                              "Dup" + std::to_string(k)));
    }
    /* An inconsistent definition of a registered tag, also ignored. */
    batch.push_back(
        field(TIFFTAG_IMAGEWIDTH, TIFF_LONG, TIFF_SETGET_UINT16, "WidthAgain"));
    ASSERT_EQ(batch.size(), kTotal);

    /* A large set with one inconsistent definition, at the end. */
    for (uint32_t i = 0; i + 1 < kTotal; i++)
    {
        refused.push_back(field(kRefusedBase + i, TIFF_LONG, TIFF_SETGET_UINT32,
                                "Refused" + std::to_string(i)));
    }
    refused.push_back(field(kRefusedBase + kTotal, TIFF_LONG,
                            TIFF_SETGET_UINT16, "RefusedMisfit"));

    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif(mem.open("w", cap.options()), &TIFFClose);
    ASSERT_NE(tif, nullptr);
    const size_t before = tif->tif_nfields;

    EXPECT_EQ(_TIFFMergeFields(tif.get(), batch.data(), kTotal),
              static_cast<int>(kTotal));
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_EQ(tif->tif_nfields, before + kUnique);
    for (uint32_t i = 0; i < kUnique; i++)
    {
        const TIFFField *fip = TIFFFindField(tif.get(), kBase + i, TIFF_ANY);
        ASSERT_NE(fip, nullptr) << i;
        EXPECT_STREQ(TIFFFieldName(fip), names[i].c_str());
    }
    EXPECT_EQ(TIFFFieldWithName(tif.get(), "Dup0"), nullptr);
    EXPECT_EQ(TIFFFieldWithName(tif.get(), "Dup49"), nullptr);
    const TIFFField *width =
        TIFFFindField(tif.get(), TIFFTAG_IMAGEWIDTH, TIFF_ANY);
    ASSERT_NE(width, nullptr);
    EXPECT_STREQ(TIFFFieldName(width), "ImageWidth");

    EXPECT_EQ(_TIFFMergeFields(tif.get(), refused.data(), kTotal), 0);
    EXPECT_TRUE(
        cap.errorsContain("Definition of tag 62601 (\"RefusedMisfit\")"));
    EXPECT_EQ(tif->tif_nfields, before + kUnique);
    EXPECT_EQ(TIFFFindField(tif.get(), kRefusedBase, TIFF_ANY), nullptr);
}

/*
 * TIFFMergeFieldInfo() chooses an array (C0) set/get type for a fixed write
 * count above one, whatever the read count, so it can make a definition
 * whose read count differs. Such a tag was read as the read count of
 * elements and copied as the write count: truncated, or a heap over-read
 * when the read count was the smaller. The public API now refuses it too.
 */
TEST(CustomFieldDefinition, LegacyDifferentCountsAreRefused)
{
    static const TIFFFieldInfo kLegacy[] = {
        {65133, 3, 2, TIFF_SHORT, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("LegacyThreeTwo")},
        {65134, 2, 3, TIFF_SHORT, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("LegacyTwoThree")},
        {65135, TIFF_VARIABLE, 3, TIFF_SHORT, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("LegacyVariableThree")},
    };
    for (const TIFFFieldInfo &info : kLegacy)
    {
        SCOPED_TRACE(info.field_name);
        MemoryTiff mem;
        ErrorCapture cap;
        TiffPtr tif(mem.open("w", cap.options()), &TIFFClose);
        ASSERT_NE(tif, nullptr);
        EXPECT_EQ(TIFFMergeFieldInfo(tif.get(), &info, 1), -1);
        EXPECT_TRUE(cap.errorsContain("different read and write counts"));
        EXPECT_EQ(TIFFFindField(tif.get(), info.field_tag, TIFF_ANY), nullptr);
    }
}

/*
 * A numeric C0 value is read as exactly the read count of elements and
 * passed without a count, so a private definition that passes a count, or
 * has a variable read count, is refused: the directory reader asserted on
 * both, and passed the array where a count was expected for the first.
 */
TEST(CustomFieldDefinition, ArrayWithoutFixedReadCountIsRefused)
{
    static const TIFFField kPassCount[] = {
        {65106, -1, -1, TIFF_SHORT, 0, TIFF_SETGET_C0_UINT16, FIELD_CUSTOM, 1,
         1, const_cast<char *>("C0PassCount"), nullptr},
    };
    static const TIFFField kVariableRead[] = {
        {65107, -1, 3, TIFF_SHORT, 0, TIFF_SETGET_C0_UINT16, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("C0VariableRead"), nullptr},
    };
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif(mem.open("w", cap.options()), &TIFFClose);
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(_TIFFMergeFields(tif.get(), kPassCount, 1), 0);
    EXPECT_TRUE(cap.errorsContain("Definition of tag 65106 (\"C0PassCount\") "
                                  "has an array set/get type but passes a "
                                  "count"));
    EXPECT_EQ(_TIFFMergeFields(tif.get(), kVariableRead, 1), 0);
    EXPECT_TRUE(cap.errorsContain(
        "Definition of tag 65107 (\"C0VariableRead\") has an array set/get "
        "type but different read and write counts (-1 and 3)"));
    EXPECT_EQ(TIFFFindField(tif.get(), 65106, TIFF_ANY), nullptr);
    EXPECT_EQ(TIFFFindField(tif.get(), 65107, TIFF_ANY), nullptr);
}

/* Whether any captured warning contains @p text. */
bool warningsContain(ErrorCapture &cap, const char *text)
{
    for (const auto &w : cap.warnings())
    {
        if (w.find(text) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

/* A consistent definition whose counts the backstop test changes after
 * registration; not const, as the merge borrows it. */
TIFFField g_backstopField[] = {
    {65136, 3, 3, TIFF_SHORT, 0, TIFF_SETGET_C0_UINT16, FIELD_CUSTOM, 1, 0,
     const_cast<char *>("Backstop"), nullptr},
};
short g_backstopReadCount = 3;
short g_backstopWriteCount = 3;
TIFFExtendProc g_backstopParent = nullptr;

void backstopExtender(TIFF *tif)
{
    g_backstopField[0].field_readcount = 3;
    g_backstopField[0].field_writecount = 3;
    if (_TIFFMergeFields(tif, g_backstopField, 1) == 1)
    {
        /* After the checks, as a buggy extender might. */
        g_backstopField[0].field_readcount = g_backstopReadCount;
        g_backstopField[0].field_writecount = g_backstopWriteCount;
    }
    if (g_backstopParent)
    {
        (*g_backstopParent)(tif);
    }
}

/*
 * The directory reader skips a numeric C0 tag whose definition does not
 * have equal fixed read and write counts, with a warning: registration
 * refuses such a definition, but should one be changed afterwards the
 * reader must not pass the setter fewer elements than it copies (a heap
 * over-read: read three, write four), or more (truncated: three, two). The
 * file holds three values, so a read count of three passes the reader's
 * own count check.
 */
TEST(CustomFieldDefinition, ReaderSkipsUnequalArrayCounts)
{
    ExtenderGuard guard(backstopExtender, &g_backstopParent);
    static const struct
    {
        short read;
        short write;
    } kCounts[] = {{3, 4}, {3, 2}, {TIFF_VARIABLE, 3}};
    for (const auto &counts : kCounts)
    {
        SCOPED_TRACE(::testing::Message() << "read count " << counts.read
                                          << ", write count " << counts.write);
        MemoryTiff mem;
        g_backstopReadCount = 3;
        g_backstopWriteCount = 3;
        {
            ErrorCapture cap;
            TiffPtr tif(mem.open("w", cap.options()), &TIFFClose);
            ASSERT_NE(tif, nullptr);
            ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, uint32_t{1}),
                      1);
            ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, uint32_t{1}),
                      1);
            ASSERT_EQ(
                TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
            const uint16_t values[3] = {7, 8, 9};
            ASSERT_EQ(TIFFSetField(tif.get(), 65136, values), 1);
            uint8_t pixel = 0;
            ASSERT_EQ(TIFFWriteScanline(tif.get(), &pixel, 0, 0), 1);
            tif.reset();
            ASSERT_TRUE(cap.errors().empty());
        }
        g_backstopReadCount = counts.read;
        g_backstopWriteCount = counts.write;
        ErrorCapture cap;
        TiffPtr tif(mem.open("r", cap.options()), &TIFFClose);
        ASSERT_NE(tif, nullptr);
        EXPECT_TRUE(warningsContain(cap, "Cannot read field \"Backstop\""));
        const uint16_t *values = nullptr;
        EXPECT_EQ(TIFFGetField(tif.get(), 65136, &values), 0);
    }
    g_backstopReadCount = 3;
    g_backstopWriteCount = 3;
    g_backstopField[0].field_readcount = 3;
    g_backstopField[0].field_writecount = 3;
}

/*
 * With both counts changed to one after registration, the reader would read
 * a one-value array and pass it to TIFFSetField(), which takes a single
 * value for a write count of one (#1157): it is skipped too. The file is
 * built directly, to hold exactly one value.
 */
TEST(CustomFieldDefinition, ReaderSkipsArrayCountsOfOne)
{
    ExtenderGuard guard(backstopExtender, &g_backstopParent);
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    const uint8_t pixel = 0;
    const uint64_t data = raw.addData(&pixel, 1);
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {1}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {1}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(data)}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {1}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {1}),
        raw.entryShort(65136, {7}),
    });
    MemoryTiff mem;
    mem.data() = raw.bytes();

    g_backstopReadCount = 1;
    g_backstopWriteCount = 1;
    ErrorCapture cap;
    TiffPtr tif(mem.open("r", cap.options()), &TIFFClose);
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(warningsContain(cap, "Cannot read field \"Backstop\""));
    const uint16_t *values = nullptr;
    EXPECT_EQ(TIFFGetField(tif.get(), 65136, &values), 0);
    tif.reset();
    g_backstopReadCount = 3;
    g_backstopWriteCount = 3;
    g_backstopField[0].field_readcount = 3;
    g_backstopField[0].field_writecount = 3;
}

const TIFFFieldInfo kReentrantGood[] = {
    {65141, 2, 2, TIFF_SHORT, FIELD_CUSTOM, 1, 0,
     const_cast<char *>("RegisteredByHandler")},
};
int g_reentrantCalls = 0;

/* An error handler that registers a valid batch on the same handle the
 * first time it is called, as an application's handler might. */
int reentrantErrorHandler(TIFF *tif, void *, const char *, const char *,
                          va_list)
{
    if (g_reentrantCalls++ == 0)
    {
        EXPECT_EQ(TIFFMergeFieldInfo(tif, kReentrantGood, 1), 0);
    }
    return 1;
}

/*
 * The failed call removes its own compatibility entry, found by its index:
 * an error handler called during the failure may have registered another
 * batch on the handle, which is kept, with its definitions still in place
 * for the field table that points at them.
 */
TEST(CustomFieldDefinition, FailedLegacyMergeKeepsHandlerRegistrations)
{
    static const TIFFFieldInfo kRefused[] = {
        {65142, 3, 2, TIFF_SHORT, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("RefusedDuringHandler")},
    };
    TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetErrorHandlerExtR(opts, reentrantErrorHandler, nullptr);
    MemoryTiff mem;
    TiffPtr tif(mem.open("w", opts), &TIFFClose);
    TIFFOpenOptionsFree(opts);
    ASSERT_NE(tif, nullptr);

    g_reentrantCalls = 0;
    EXPECT_EQ(TIFFMergeFieldInfo(tif.get(), kRefused, 1), -1);
    EXPECT_GE(g_reentrantCalls, 1);
    EXPECT_EQ(tif->tif_nfieldscompat, 1u);
    EXPECT_EQ(TIFFFindField(tif.get(), 65142, TIFF_ANY), nullptr);
    const TIFFField *fip = TIFFFindField(tif.get(), 65141, TIFF_ANY);
    ASSERT_NE(fip, nullptr);
    EXPECT_STREQ(TIFFFieldName(fip), "RegisteredByHandler");
    EXPECT_EQ(TIFFFieldWriteCount(fip), 2);
}

int g_resetCalls = 0;

/* An error handler that resets the directory of the same handle the first
 * time it is called, which frees the compatibility table. */
int resettingErrorHandler(TIFF *tif, void *, const char *, const char *,
                          va_list)
{
    if (g_resetCalls++ == 0)
    {
        EXPECT_EQ(TIFFCreateDirectory(tif), 0);
    }
    return 1;
}

/*
 * A failed call keeps its definitions private until they are merged, so an
 * error handler that resets the directory, freeing the compatibility table,
 * cannot leave the failed call pointing into freed or unrelated entries. The
 * handle stays consistent and usable.
 */
TEST(CustomFieldDefinition, FailedLegacyMergeSurvivesDirectoryReset)
{
    static const TIFFFieldInfo kFirst[] = {
        {65143, 2, 2, TIFF_SHORT, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("BeforeReset")},
    };
    static const TIFFFieldInfo kRefused[] = {
        {65144, 3, 2, TIFF_SHORT, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("RefusedDuringReset")},
    };
    static const TIFFFieldInfo kAfter[] = {
        {65145, 2, 2, TIFF_SHORT, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("AfterReset")},
    };
    TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetErrorHandlerExtR(opts, resettingErrorHandler, nullptr);
    MemoryTiff mem;
    TiffPtr tif(mem.open("w", opts), &TIFFClose);
    TIFFOpenOptionsFree(opts);
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFMergeFieldInfo(tif.get(), kFirst, 1), 0);
    ASSERT_EQ(tif->tif_nfieldscompat, 1u);

    g_resetCalls = 0;
    EXPECT_EQ(TIFFMergeFieldInfo(tif.get(), kRefused, 1), -1);
    EXPECT_GE(g_resetCalls, 1);
    /* The reset dropped the earlier batch with the rest of the table. */
    EXPECT_EQ(tif->tif_nfieldscompat, 0u);
    EXPECT_EQ(TIFFFindField(tif.get(), 65143, TIFF_ANY), nullptr);
    EXPECT_EQ(TIFFFindField(tif.get(), 65144, TIFF_ANY), nullptr);

    EXPECT_EQ(TIFFMergeFieldInfo(tif.get(), kAfter, 1), 0);
    EXPECT_EQ(tif->tif_nfieldscompat, 1u);
    const TIFFField *fip = TIFFFindField(tif.get(), 65145, TIFF_ANY);
    ASSERT_NE(fip, nullptr);
    EXPECT_STREQ(TIFFFieldName(fip), "AfterReset");
}

TIFF *g_visibilityHandle = nullptr;
int g_visibleDuringError = 0;
int g_visibilityErrors = 0;

/* An error handler that records whether the batch being registered is
 * already visible to tag lookups while it reports an error. */
int visibilityErrorHandler(TIFF *, void *, const char *, const char *, va_list)
{
    g_visibilityErrors++;
    if (g_visibilityHandle != nullptr &&
        TIFFFindField(g_visibilityHandle, 65146, TIFF_ANY) != nullptr)
    {
        g_visibleDuringError++;
    }
    return 1;
}

/*
 * The compatibility entry is reserved before the definitions are merged, so
 * when that allocation fails no handler can see definitions that are then
 * freed: an application handler setting one of those tags would otherwise
 * leave a directory value pointing at a freed definition. The allocation
 * limit is lowered so that the call's own copy of the batch and the field
 * table's growth fit, but the compatibility entry does not.
 */
TEST(CustomFieldDefinition, FailedReservationPublishesNothing)
{
    static const TIFFFieldInfo kBatch[] = {
        {65146, 2, 2, TIFF_SHORT, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("NotYetVisible")},
    };
    TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
    ASSERT_NE(opts, nullptr);
    TIFFOpenOptionsSetErrorHandlerExtR(opts, visibilityErrorHandler, nullptr);
    /* Track allocations from the start, so the limit can be lowered later. */
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(opts, 1 << 24);
    MemoryTiff mem;
    TiffPtr tif(mem.open("w", opts), &TIFFClose);
    TIFFOpenOptionsFree(opts);
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(tif->tif_nfieldscompat, 0u);

    const tmsize_t saved = tif->tif_max_cumulated_mem_alloc;
    /* Room for the batch and for one more field table pointer, which the
     * merge adds, but not for a compatibility entry. */
    static_assert(sizeof(TIFFFieldArray) > sizeof(TIFFField *),
                  "the entry must not fit where the pointer does");
    tif->tif_max_cumulated_mem_alloc =
        tif->tif_cur_cumulated_mem_alloc +
        static_cast<tmsize_t>(sizeof(TIFFField) + sizeof(TIFFField *));
    g_visibilityHandle = tif.get();
    g_visibleDuringError = 0;
    g_visibilityErrors = 0;
    EXPECT_EQ(TIFFMergeFieldInfo(tif.get(), kBatch, 1), -1);
    g_visibilityHandle = nullptr;
    tif->tif_max_cumulated_mem_alloc = saved;
    EXPECT_GE(g_visibilityErrors, 1);
    EXPECT_EQ(g_visibleDuringError, 0);
    EXPECT_EQ(TIFFFindField(tif.get(), 65146, TIFF_ANY), nullptr);
    EXPECT_EQ(tif->tif_nfieldscompat, 0u);

    EXPECT_EQ(TIFFMergeFieldInfo(tif.get(), kBatch, 1), 0);
    EXPECT_NE(TIFFFindField(tif.get(), 65146, TIFF_ANY), nullptr);
    EXPECT_EQ(tif->tif_nfieldscompat, 1u);
}

/*
 * A failed TIFFMergeFieldInfo() call keeps nothing: no compatibility entry
 * holding its converted definitions remains, whether the merge refused
 * them or their counts were invalid, so repeated failures do not use up the
 * handle's allocation budget. A later valid call still registers.
 */
TEST(CustomFieldDefinition, FailedLegacyMergeKeepsNothing)
{
    static const TIFFFieldInfo kRefused[] = {
        {65137, 3, 2, TIFF_SHORT, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("RefusedThreeTwo")},
    };
    static const TIFFFieldInfo kBadCount[] = {
        {65138, -4, 1, TIFF_SHORT, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("BadCount")},
    };
    static const TIFFFieldInfo kGood[] = {
        {65139, 2, 2, TIFF_SHORT, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("GoodPair")},
    };
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif(mem.open("w", cap.options()), &TIFFClose);
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFMergeFieldInfo(tif.get(), kRefused, 1), -1);
    EXPECT_EQ(TIFFMergeFieldInfo(tif.get(), kRefused, 1), -1);
    EXPECT_EQ(TIFFMergeFieldInfo(tif.get(), kBadCount, 1), -1);
    /* No entries remain; spare capacity may. */
    EXPECT_EQ(tif->tif_nfieldscompat, 0u);

    EXPECT_EQ(TIFFMergeFieldInfo(tif.get(), kGood, 1), 0);
    EXPECT_EQ(tif->tif_nfieldscompat, 1u);
    EXPECT_NE(TIFFFindField(tif.get(), 65139, TIFF_ANY), nullptr);
}

/*
 * One inconsistent definition refuses the whole set, so a codec or an
 * extender never ends up with half of its fields. Consistent definitions
 * of the shapes the library uses are accepted: rationals stored as float or
 * double, 64-bit IFD storage and a C0 array of a fixed count above one.
 */
TEST(CustomFieldDefinition, ConsistentDefinitionsAreAccepted)
{
    static const TIFFField kGood[] = {
        {65110, 1, 1, TIFF_RATIONAL, 0, TIFF_SETGET_DOUBLE, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("GoodRatDouble"), nullptr},
        {65111, 1, 1, TIFF_SRATIONAL, 0, TIFF_SETGET_FLOAT, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("GoodSRatFloat"), nullptr},
        {65112, 1, 1, TIFF_IFD, 0, TIFF_SETGET_IFD8, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("GoodIfd8"), nullptr},
        {65113, 2, 2, TIFF_FLOAT, 0, TIFF_SETGET_C0_FLOAT, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("GoodPair"), nullptr},
        {65114, 1, 1, TIFF_LONG, 0, TIFF_SETGET_UINT32, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("GoodLong"), nullptr},
    };
    static const TIFFField kMixed[] = {
        {65120, 1, 1, TIFF_LONG, 0, TIFF_SETGET_UINT32, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("MixedGood"), nullptr},
        {65121, 1, 1, TIFF_SHORT, 0, TIFF_SETGET_UINT32, FIELD_CUSTOM, 1, 0,
         const_cast<char *>("MixedBad"), nullptr},
    };
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif(mem.open("w", cap.options()), &TIFFClose);
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(_TIFFMergeFields(tif.get(), kGood, 5), 5);
    for (const TIFFField &f : kGood)
    {
        EXPECT_NE(TIFFFindField(tif.get(), f.field_tag, TIFF_ANY), nullptr)
            << f.field_name;
    }
    EXPECT_TRUE(cap.errors().empty());

    EXPECT_EQ(_TIFFMergeFields(tif.get(), kMixed, 2), 0);
    EXPECT_EQ(TIFFFindField(tif.get(), 65120, TIFF_ANY), nullptr);
    EXPECT_EQ(TIFFFindField(tif.get(), 65121, TIFF_ANY), nullptr);
}

/*
 * Every field the handle has registered satisfies the numeric C0 count rule
 * that the directory reader applies to all fields, built-in ones included.
 */
void expectC0CountsValid(TIFF *tif, const char *stage)
{
    for (size_t i = 0; i < tif->tif_nfields; i++)
    {
        const TIFFField *fip = tif->tif_fields[i];
        EXPECT_TRUE(_TIFFFieldC0CountsAreValid(fip))
            << stage << ": " << fip->field_name;
    }
}

/*
 * Every built-in field table passes the check: the core table on open, every
 * configured codec's table, and the EXIF and GPS tables, and every field
 * registered at each stage meets the reader's numeric C0 count rule.
 */
TEST(CustomFieldDefinition, BuiltInTablesAreConsistent)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TiffPtr tif(mem.open("w", cap.options()), &TIFFClose);
    ASSERT_NE(tif, nullptr);
    expectC0CountsValid(tif.get(), "core");
    TIFFCodec *codecs = TIFFGetConfiguredCODECs();
    ASSERT_NE(codecs, nullptr);
    for (const TIFFCodec *c = codecs; c->name != nullptr; c++)
    {
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_COMPRESSION, c->scheme), 1)
            << c->name;
        expectC0CountsValid(tif.get(), c->name);
    }
    _TIFFfree(codecs);
    EXPECT_EQ(TIFFCreateEXIFDirectory(tif.get()), 0);
    expectC0CountsValid(tif.get(), "EXIF");
    EXPECT_EQ(TIFFCreateGPSDirectory(tif.get()), 0);
    expectC0CountsValid(tif.get(), "GPS");
    for (const auto &e : cap.errors())
    {
        ADD_FAILURE() << e;
    }
}

} // namespace
