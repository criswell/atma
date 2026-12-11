/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file fs.c
 * \brief ZXN filesystem backend: esxDOS under the atma_fs seam.
 * \ingroup fs
 *
 * Paths resolve against the .nex's directory: the esxDOS current directory
 * when a .nex starts is the directory that file lives in (verified on
 * hardware). The game owns locating its data: it can run from the .nex's
 * directory, or open paths relative to it.
 */

#include <arch/zxn/esxdos.h>
#include <arch/zxn.h>
#include <errno.h>

#include "atma/fs.h"

/** Backend-private state for one open file. */
struct atma_file {
    u8 handle;   /* esxDOS handle; 0xFF marks a free slot */
    u8 state;    /* sticky result: FS_STATE_* below */
};

/* Sticky read state. Once set, reads report it without touching the
 * hardware, until close. */
#define FS_STATE_FRESH 0u
#define FS_STATE_EOF   1u
#define FS_STATE_ERROR 2u

/** Static pool: no heap on zxn. Slots are found by the 0xFF sentinel,
 * which can never be a live handle (esx_f_open failure value). */
#define ATMA_FS_MAX_OPEN 4u   /* V1 shapes never exceed 1; headroom is cheap */

static struct atma_file file_pool[ATMA_FS_MAX_OPEN] = {
    {0xFF, FS_STATE_FRESH}, {0xFF, FS_STATE_FRESH},
    {0xFF, FS_STATE_FRESH}, {0xFF, FS_STATE_FRESH},
};

/* Reused fstat buffer: esx_f_fstat fills size (u32) and friends. */
static struct esx_stat st;

/* Slot-1 ROM wrap, the zxn backend rule.
 *
 * File ops must happen with ROM in the bottom 16k, but atma's gfx init
 * pages Layer 2 through MMU slot 1 (0x2000-0x3FFF) and leaves it there.
 * rst $08 vectors through that slot, so an unwrapped call after gfx
 * init jumps into pixel data and dies.
 *
 * Rules for every esxDOS call site:
 * - The window is flat: no early returns between begin and end.
 * - Windows never nest: a wrapped function calls no wrapped helper.
 */

static u8 saved_mmu1;

static void esx_begin(void)
{
    saved_mmu1 = ZXN_READ_REG(REG_MMU1);
    ZXN_WRITE_REG(REG_MMU1, 0xFF);   /* ROM back over 0x2000-0x3FFF */
}

static void esx_end(void)
{
    ZXN_WRITE_REG(REG_MMU1, saved_mmu1);
}

atma_file *atma_fs_open(const char *path, atma_fs_mode mode)
{
    u8 fmode;
    u8 handle;
    u8 i;

    if (!path) return NULL;

    /* Mode maps access + disposition bits. WRITE must carry CREAT_TRUNC:
     * the header promises create-if-missing, truncate-if-present. Any
     * other mode value gives NULL, per the header. */
    if (mode == ATMA_FS_READ)
        fmode = ESX_MODE_READ | ESX_MODE_OPEN_EXIST;
    else if (mode == ATMA_FS_WRITE)
        fmode = ESX_MODE_WRITE | ESX_MODE_OPEN_CREAT_TRUNC;
    else
        return NULL;

    for (i = 0; i < ATMA_FS_MAX_OPEN; ++i)
        if (file_pool[i].handle == 0xFF) break;
    if (i == ATMA_FS_MAX_OPEN) return NULL;   /* pool exhausted */

    esx_begin();
    errno = 0;
    handle = esx_f_open(path, fmode);
    esx_end();

    /* Spike discipline (fsread4): some failures show only in the handle,
     * some only in errno; check both. */
    if (handle == 0xFF || errno != 0) return NULL;

    file_pool[i].handle = handle;
    file_pool[i].state = FS_STATE_FRESH;
    return &file_pool[i];
}

u32 atma_fs_size(atma_file *f)
{
    u8 r;

    if (!f) return 0;

    esx_begin();
    errno = 0;
    r = esx_f_fstat(f->handle, &st);
    esx_end();

    if (r != 0 || errno != 0) return 0;
    return st.size;
}

atma_fs_result atma_fs_read(atma_file *f, void *dst, u32 bytes, u32 *bytes_read)
{
    u16 count;

    if (!bytes_read) return ATMA_FS_ERROR;
    *bytes_read = 0;
    if (!f || (!dst && bytes != 0)) return ATMA_FS_ERROR;

    /* Sticky states report without any esxDOS call. */
    if (f->state == FS_STATE_EOF) return ATMA_FS_EOF;
    if (f->state == FS_STATE_ERROR) return ATMA_FS_ERROR;
    if (bytes == 0) return ATMA_FS_OK;   /* dst untouched, may be NULL */

    esx_begin();
    errno = 0;
    count = esx_f_read(f->handle, dst, bytes);
    esx_end();

    *bytes_read = count;

    if (errno != 0) {
        f->state = FS_STATE_ERROR;
        return ATMA_FS_ERROR;
    }
    if (count < bytes) {
        /* Includes count 0: the header says EOF's partial count is
         * "possibly 0". */
        f->state = FS_STATE_EOF;
        return ATMA_FS_EOF;
    }
    return ATMA_FS_OK;
}

u32 atma_fs_write(atma_file *f, const void *src, u32 bytes)
{
    u16 count;

    if (!f || !src || !bytes) return 0;
    /* A sticky error state fails writes too (reads-after-failed-write
     * are promised to report ERROR; keep writes consistent). */
    if (f->state == FS_STATE_ERROR) return 0;
    if (bytes > 0xFFFFu) return 0;   /* u16 esxDOS count limit */

    esx_begin();
    errno = 0;
    count = esx_f_write(f->handle, (void *)src, bytes);
    esx_end();

    if (errno != 0 || count < bytes) {
        /* Short write is unambiguously a failure (header). */
        f->state = FS_STATE_ERROR;
        return count;
    }
    return count;
}

void atma_fs_close(atma_file *f)
{
    if (!f) return;

    esx_begin();
    errno = 0;
    (void)esx_f_close(f->handle);
    esx_end();

    f->handle = 0xFF;   /* mark free */
    f->state = FS_STATE_FRESH;   /* recycled slots start clean */
}
