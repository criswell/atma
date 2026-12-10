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
