/*
 * Copyright (c) 2026, Nathan Chandrasekar <nathan at donmakino.com>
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
 * Test that the compiler takes the size of a block returned by the memory
 * allocation functions from the right arguments, as declared with
 * TIFF_ATTRIBUTE_ALLOC_SIZE() and TIFF_ATTRIBUTE_ALLOC_SIZE2(). A wrong
 * argument number would make _FORTIFY_SOURCE or -fsanitize=object-size
 * reject valid accesses. The test checks nothing, and passes, when the
 * compiler cannot compute the size (no __builtin_dynamic_object_size(), or
 * no optimization).
 */

#include "tif_config.h"

#include <stdio.h>
#include <stdlib.h>

#include "tiffio.h"
#include "tiffiop.h"

#if defined(__has_builtin)
#if __has_builtin(__builtin_dynamic_object_size)
#define BLOCK_SIZE(p) __builtin_dynamic_object_size((p), 0)
#endif
#endif
#ifndef BLOCK_SIZE
#define BLOCK_SIZE(p) ((size_t)-1)
#endif

static int nchecked = 0;

static int check_size(const char *what, size_t size, size_t expected)
{
    if (size == (size_t)-1)
        return 0;
    nchecked++;
    if (size != expected)
    {
        fprintf(stderr,
                "%s: compiler sees %" TIFF_SIZE_FORMAT
                " bytes instead of %" TIFF_SIZE_FORMAT "\n",
                what, size, expected);
        return 1;
    }
    return 0;
}

int main(void)
{
    int ret = 0;
    char *p;

    p = (char *)_TIFFmalloc(24);
    if (p == NULL)
        return 1;
    ret += check_size("_TIFFmalloc(24)", BLOCK_SIZE(p), 24);
    p = (char *)_TIFFrealloc(p, 40);
    if (p == NULL)
        return 1;
    ret += check_size("_TIFFrealloc(p, 40)", BLOCK_SIZE(p), 40);
    _TIFFfree(p);

    /* With a NULL TIFF handle, these use no memory limit. */
    p = (char *)_TIFFCheckMalloc(NULL, 5, 7, "test");
    if (p == NULL)
        return 1;
    ret += check_size("_TIFFCheckMalloc(NULL, 5, 7)", BLOCK_SIZE(p), 35);
    p = (char *)_TIFFCheckRealloc(NULL, p, 6, 9, "test");
    if (p == NULL)
        return 1;
    ret += check_size("_TIFFCheckRealloc(NULL, p, 6, 9)", BLOCK_SIZE(p), 54);
    _TIFFfree(p);

    if (nchecked == 0)
        printf("Allocation sizes are not visible to this compiler or build: "
               "nothing checked\n");
    else
        printf("%d allocation sizes checked\n", nchecked);
    return ret == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
