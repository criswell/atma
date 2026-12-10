/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file host_fs.c
 * \brief Host filesystem seam: reading and writing whole game files.
 * \ingroup fs
 *
 * The host backend uses stdio to read and write files in the game's data
 * root. The Next backend uses esxDOS. The game names files by a path that
 * is resolved against the data root (see the data-root notes in the design
 * doc); the backend opens, transfers bytes and closes. There is no virtual
 * filesystem, no directory listing and no path machinery beyond that: V1 is
 * the five calls a level loader and a save system need.
 */

#include <stdio.h>
#include <stdlib.h>

#include "atma/fs.h"

struct atma_file {
    FILE *stream;
};

atma_file *atma_fs_open(const char *path, atma_fs_mode mode)
{
    const char *fmode;
    atma_file *file;

    if (!path) return NULL;

    switch (mode) {
        case ATMA_FS_READ:  fmode = "rb"; break;
        case ATMA_FS_WRITE: fmode = "wb"; break;
        default: return NULL;
    }

    file = malloc(sizeof *file);
    if (!file) return NULL;

    file->stream = fopen(path, fmode);
    if (!file->stream) {
        free(file);
        return NULL;
    }

    return file;
}

u32 atma_fs_size(atma_file *f)
{
    long position;
    long end;

    if (!f) return 0;

    position = ftell(f->stream);
    if (position < 0) return 0;

    if (fseek(f->stream, 0, SEEK_END) != 0) {
        (void)fseek(f->stream, position, SEEK_SET);
        return 0;
    }

    end = ftell(f->stream);
    if (fseek(f->stream, position, SEEK_SET) != 0) return 0;

    /* ftell returns a long, but the API returns a u32. Clamp to 0 if the
     * file is larger than 4 GiB, which is not supported by the engine. */
    if (end < 0 || (unsigned long)end > (unsigned long)(u32)-1) return 0;

    return (u32)end;
}

atma_fs_result atma_fs_read(
    atma_file *f, void *dst, u32 bytes, u32 *bytes_read)
{
    size_t count;

    if (!bytes_read) return ATMA_FS_ERROR;
    *bytes_read = 0;

    if (!f || (!dst && bytes != 0)) return ATMA_FS_ERROR;
    if (bytes == 0) return ATMA_FS_OK;

    count = fread(dst, 1, bytes, f->stream);
    *bytes_read = (u32)count;

    if (ferror(f->stream)) return ATMA_FS_ERROR;
    if (feof(f->stream)) return ATMA_FS_EOF;
    return ATMA_FS_OK;
}

u32 atma_fs_write(atma_file *f, const void *src, u32 bytes)
{
    if (!f || !src || !bytes) return 0;
    return (u32)fwrite(src, 1, bytes, f->stream);
}

void atma_fs_close(atma_file *f)
{
    if (!f) return;
    fclose(f->stream);
    free(f);
}
