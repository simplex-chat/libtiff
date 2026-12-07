/* Copyright (c) 2026 The libtiff contributors
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * the copyright holders may not be used in any advertising or publicity
 * relating to the software without their specific, prior written permission.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY WARRANTY
 * OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 */

#ifndef TIFF_MEMORY_READER_H
#define TIFF_MEMORY_READER_H

#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <tiffio.h>

#define TIFF_FUZZ_MAX_ALLOC (64 * 1024 * 1024)

struct TIFFMemoryReader
{
    const uint8_t *data;
    toff_t size;
    toff_t offset;
};

static tmsize_t TIFFMemoryRead(thandle_t handle, void *buffer, tmsize_t size)
{
    TIFFMemoryReader *reader = static_cast<TIFFMemoryReader *>(handle);
    if (size < 0 || reader->offset >= reader->size)
    {
        return 0;
    }

    toff_t available = reader->size - reader->offset;
    if (static_cast<toff_t>(size) > available)
    {
        size = static_cast<tmsize_t>(available);
    }

    memcpy(buffer, reader->data + reader->offset, static_cast<size_t>(size));
    reader->offset += static_cast<toff_t>(size);
    return size;
}

static tmsize_t TIFFMemoryWrite(thandle_t, void *, tmsize_t) { return 0; }

static toff_t TIFFMemorySeek(thandle_t handle, toff_t offset, int whence)
{
    TIFFMemoryReader *reader = static_cast<TIFFMemoryReader *>(handle);
    toff_t base;

    switch (whence)
    {
        case SEEK_SET:
            base = 0;
            break;
        case SEEK_CUR:
            base = reader->offset;
            break;
        case SEEK_END:
            base = reader->size;
            break;
        default:
            return static_cast<toff_t>(-1);
    }

    if (offset > static_cast<toff_t>(-1) - base)
    {
        return static_cast<toff_t>(-1);
    }

    reader->offset = base + offset;
    return reader->offset;
}

static int TIFFMemoryClose(thandle_t) { return 0; }

static toff_t TIFFMemorySize(thandle_t handle)
{
    return static_cast<TIFFMemoryReader *>(handle)->size;
}

static TIFF *TIFFOpenMemory(const char *name, const uint8_t *data, size_t size,
                            TIFFMemoryReader *reader)
{
    TIFFOpenOptions *options = TIFFOpenOptionsAlloc();
    if (options == nullptr)
    {
        return nullptr;
    }

    reader->data = data;
    reader->size = static_cast<toff_t>(size);
    reader->offset = 0;

    TIFFOpenOptionsSetMaxSingleMemAlloc(options, TIFF_FUZZ_MAX_ALLOC);
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(options, TIFF_FUZZ_MAX_ALLOC);
    TIFF *tif = TIFFClientOpenExt(name, "r", static_cast<thandle_t>(reader),
                                  TIFFMemoryRead, TIFFMemoryWrite,
                                  TIFFMemorySeek, TIFFMemoryClose,
                                  TIFFMemorySize, nullptr, nullptr, options);
    TIFFOpenOptionsFree(options);
    return tif;
}

/*
 * Growable in-memory stream for the write ("w") direction: the library
 * writes a complete TIFF into this buffer, which the harness then re-opens
 * read-only for a decode round trip. Complements the read-only helper
 * above.
 */
#define TIFF_FUZZ_MAX_FILE (8 * 1024 * 1024)

struct TIFFMemoryBuffer
{
    uint8_t *data = nullptr;
    toff_t size = 0;     /* bytes actually populated */
    toff_t capacity = 0; /* allocated bytes */
    toff_t offset = 0;   /* current read/write position */
};

static int TIFFMemoryBufferInit(TIFFMemoryBuffer *b)
{
    b->capacity = 64 * 1024;
    b->data = static_cast<uint8_t *>(malloc(b->capacity));
    b->size = 0;
    b->offset = 0;
    return b->data != nullptr;
}

static void TIFFMemoryBufferFree(TIFFMemoryBuffer *b)
{
    free(b->data);
    b->data = nullptr;
    b->size = b->capacity = b->offset = 0;
}

static tmsize_t TIFFMemoryWriteProc(thandle_t handle, void *buffer,
                                    tmsize_t size)
{
    TIFFMemoryBuffer *b = static_cast<TIFFMemoryBuffer *>(handle);
    if (size < 0 || b == nullptr || b->data == nullptr)
    {
        return 0;
    }
    if (static_cast<toff_t>(size) > TIFF_FUZZ_MAX_FILE ||
        b->offset >= TIFF_FUZZ_MAX_FILE)
    {
        return 0;
    }
    if (b->offset + static_cast<toff_t>(size) > TIFF_FUZZ_MAX_FILE)
    {
        size = static_cast<tmsize_t>(TIFF_FUZZ_MAX_FILE - b->offset);
    }
    /* Grow BEFORE touching the buffer: libtiff legitimately seeks past
     * the end to reserve space, so offset may be far beyond capacity and
     * the gap-fill below must never run against the old allocation. */
    if (b->offset + static_cast<toff_t>(size) > b->capacity)
    {
        toff_t want = b->offset + static_cast<toff_t>(size);
        toff_t cap = b->capacity;
        while (cap < want)
        {
            cap *= 2;
        }
        uint8_t *grown = static_cast<uint8_t *>(realloc(b->data, cap));
        if (grown == nullptr)
        {
            return 0;
        }
        b->data = grown;
        b->capacity = cap;
    }
    if (b->offset > b->size)
    {
        /* libtiff seeks past the end to reserve space: zero-fill the gap. */
        memset(b->data + b->size, 0, static_cast<size_t>(b->offset - b->size));
        b->size = b->offset;
    }
    memcpy(b->data + b->offset, buffer, static_cast<size_t>(size));
    b->offset += static_cast<toff_t>(size);
    if (b->offset > b->size)
    {
        b->size = b->offset;
    }
    return size;
}

static tmsize_t TIFFMemoryReadProc(thandle_t handle, void *buffer,
                                   tmsize_t size)
{
    TIFFMemoryBuffer *b = static_cast<TIFFMemoryBuffer *>(handle);
    if (size < 0 || b->offset >= b->size)
    {
        return 0;
    }
    toff_t available = b->size - b->offset;
    if (static_cast<toff_t>(size) > available)
    {
        size = static_cast<tmsize_t>(available);
    }
    memcpy(buffer, b->data + b->offset, static_cast<size_t>(size));
    b->offset += static_cast<toff_t>(size);
    return size;
}

static toff_t TIFFMemorySeekProc(thandle_t handle, toff_t offset, int whence)
{
    TIFFMemoryBuffer *b = static_cast<TIFFMemoryBuffer *>(handle);
    toff_t base;
    switch (whence)
    {
        case SEEK_SET:
            base = 0;
            break;
        case SEEK_CUR:
            base = b->offset;
            break;
        case SEEK_END:
            base = b->size;
            break;
        default:
            return static_cast<toff_t>(-1);
    }
    if (offset > TIFF_FUZZ_MAX_FILE || base > TIFF_FUZZ_MAX_FILE - offset)
    {
        return static_cast<toff_t>(-1);
    }
    b->offset = base + offset;
    return b->offset;
}

static int TIFFMemoryCloseProc(thandle_t) { return 0; }

static toff_t TIFFMemorySizeProc(thandle_t handle)
{
    return static_cast<TIFFMemoryBuffer *>(handle)->size;
}

static TIFF *TIFFMemoryBufferOpenWrite(TIFFMemoryBuffer *b)
{
    TIFFOpenOptions *options = TIFFOpenOptionsAlloc();
    if (options == nullptr)
    {
        return nullptr;
    }
    TIFF *tif = TIFFClientOpenExt(
        "memory.tif", "w", static_cast<thandle_t>(b), TIFFMemoryReadProc,
        TIFFMemoryWriteProc, TIFFMemorySeekProc, TIFFMemoryCloseProc,
        TIFFMemorySizeProc, nullptr, nullptr, options);
    TIFFOpenOptionsFree(options);
    return tif;
}

static TIFF *TIFFMemoryBufferOpenRead(TIFFMemoryBuffer *b)
{
    TIFFOpenOptions *options = TIFFOpenOptionsAlloc();
    if (options == nullptr)
    {
        return nullptr;
    }
    TIFFOpenOptionsSetMaxSingleMemAlloc(options, TIFF_FUZZ_MAX_ALLOC);
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(options, TIFF_FUZZ_MAX_ALLOC);
    TIFF *tif = TIFFClientOpenExt(
        "memory.tif", "r", static_cast<thandle_t>(b), TIFFMemoryReadProc,
        TIFFMemoryWriteProc, TIFFMemorySeekProc, TIFFMemoryCloseProc,
        TIFFMemorySizeProc, nullptr, nullptr, options);
    TIFFOpenOptionsFree(options);
    return tif;
}

#endif
