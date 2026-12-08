/**
 * @file tif_jpeg_16.c
 * @brief Reuse the JPEG bridge with the sixteen-bit lossless dependency ABI.
 * @ingroup libtiff_private_jpeg
 *
 * libjpeg-turbo 3.0 and later decode and encode lossless JPEG (ITU-T T.81
 * process 14, SOF3) with 13 to 16 bits per sample through its jpeg16_*
 * functions, as used for 16-bit JPEG-compressed TIFF and DNG images. This
 * translation compiles tif_jpeg.c again for those functions and sample types.
 */

#include "tiffiop.h"

#if defined(HAVE_JPEGTURBO_DUAL_MODE_8_12) &&                                  \
    defined(HAVE_JPEGTURBO_LOSSLESS_16)

/**
 * @brief Select sixteen-bit types in the included common implementation.
 * @ingroup libtiff_private_jpeg
 *
 * Affects this source translation only; does not allocate, do I/O or
 * transfer ownership.
 */
#define FROM_TIF_JPEG_16

#ifdef TIFFInitJPEG
#undef TIFFInitJPEG
#endif
/**
 * @brief Rename the shared initialiser to TIFFInitJPEG_16.
 * @ingroup libtiff_private_jpeg
 *
 * Affects this source translation only; does not allocate, do I/O or
 * transfer ownership.
 */
#define TIFFInitJPEG TIFFInitJPEG_16

#ifdef TIFFJPEGIsFullStripRequired
#undef TIFFJPEGIsFullStripRequired
#endif
/**
 * @brief Rename the shared whole-strile probe to its sixteen-bit counterpart.
 * @ingroup libtiff_private_jpeg
 *
 * Affects this source translation only; does not allocate, do I/O or
 * transfer ownership.
 */
#define TIFFJPEGIsFullStripRequired TIFFJPEGIsFullStripRequired_16

/**
 * @brief Sixteen-bit copy of TIFFInitJPEG() produced by the rename above.
 * @ingroup libtiff_private_jpeg
 *
 * Emitted as a by-product of compiling tif_jpeg.c under the sixteen-bit ABI,
 * where the shared TIFFInitJPEG definition is renamed so the symbols do not
 * clash. It is not registered in the codec table and not called by the
 * library; sixteen-bit switching uses TIFFReInitJPEG_16() instead. If called,
 * it would behave as TIFFInitJPEG() with sixteen-bit dependency types.
 * Compiled only when libjpeg-turbo provides the sixteen-bit lossless API.
 *
 * @param[in,out] tif Borrowed live handle whose codec-owned state and
 * methods are installed.
 * @param[in] scheme COMPRESSION_JPEG.
 * @return One after installation, zero on detected field/allocation
 * failure.
 */
int TIFFInitJPEG_16(TIFF *tif, int scheme);

/* Compile the codec again for 16-bit samples */
#include "tif_jpeg.c" /* NOLINT(bugprone-suspicious-include) */

int TIFFReInitJPEG_16(TIFF *tif, const JPEGOtherSettings *otherSettings,
                      int scheme, int is_encode)
{
    JPEGState *sp;
    uint8_t *new_tif_data;

    (void)scheme;
    assert(scheme == COMPRESSION_JPEG);

    new_tif_data =
        (uint8_t *)_TIFFreallocExt(tif, tif->tif_data, sizeof(JPEGState));

    if (new_tif_data == NULL)
    {
        TIFFErrorExtR(tif, "TIFFReInitJPEG_16",
                      "No space for JPEG state block");
        return 0;
    }

    tif->tif_data = new_tif_data;
    _TIFFmemset(tif->tif_data, 0, sizeof(JPEGState));

    TIFFInitJPEGCommon(tif);

    sp = JState(tif);
    sp->otherSettings = *otherSettings;

    if (is_encode)
    {
        return JPEGSetupEncode(tif);
    }
    else
    {
        return JPEGSetupDecode(tif);
    }
}

#endif /* defined(HAVE_JPEGTURBO_DUAL_MODE_8_12) &&                            \
          defined(HAVE_JPEGTURBO_LOSSLESS_16) */
