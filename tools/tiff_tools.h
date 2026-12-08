/*
 * Shared helpers for libtiff command line tools.
 */

#ifndef TIFF_TOOLS_H
#define TIFF_TOOLS_H

#include "tiffio.h"

#ifdef __cplusplus
extern "C"
{
#endif

    int TIFFToolsParseMemoryLimitMiB(const char *arg, tmsize_t *limit);

    /*
     * Whether a run that fails may remove its output file @p path; call it
     * before opening the output.  True when @p path does not exist yet, so
     * that the run creates it, or names a regular file that is not opened
     * for appending (@p appending nonzero).  An existing file that is
     * appended to, and anything that is not a regular file, such as
     * /dev/null or a FIFO, is never removed.
     */
    int TIFFToolsOutputRemovable(const char *path, int appending);

#ifdef __cplusplus
}
#endif

#endif
