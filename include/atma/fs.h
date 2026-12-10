/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file fs.h
 * \brief Filesystem seam: reading and writing whole game files.
 *
 * A thin byte-file seam over each platform's storage: stdio on host,
 * esxDOS on ZX Spectrum Next. The game names files by a path that is
 * resolved against the game's data root (see the data-root notes in
 * the design doc); the backend opens, transfers bytes and closes.
 * There is no virtual filesystem, no directory listing and no path
 * machinery beyond that: V1 is the five calls a level loader and a
 * save system need.
 */

#ifndef ATMA_FS_H
#define ATMA_FS_H

#include "types.h"

/** \brief Open file handle. The definition is backend-private. */
typedef struct atma_file atma_file;

/** \brief Access mode for atma_fs_open(). Exactly one per call. */
typedef enum {
    ATMA_FS_READ = 1,   /**< Open an existing file for reading.
                         *   Returns NULL if the file does not exist
                         *   or cannot be opened. */
    ATMA_FS_WRITE = 2   /**< Open a file for writing. Creates the file
                         *   if missing, truncates it if present.
                         *   Returns NULL if the file cannot be
                         *   opened. */
} atma_fs_mode;

/** \brief Result of a read or write operation. */
typedef enum {
    ATMA_FS_OK,
    ATMA_FS_EOF,
    ATMA_FS_ERROR
} atma_fs_result;

/**
 * \brief Open a file in the given access mode.
 *
 * \param path File path, resolved against the game's data root.
 * \param mode Access mode: exactly one of ATMA_FS_READ or
 *        ATMA_FS_WRITE.
 * \return Pointer to an open file, or NULL on error.
 */
atma_file *atma_fs_open(const char *path, atma_fs_mode mode);

/**
 * \brief Determine the size of a file.
 *
 * \param f Pointer to an open file.
 * \return Size of the file in bytes, or 0 if the file is NULL or the
 *         size cannot be determined.
 */
u32 atma_fs_size(atma_file *f);

/**
 * \brief Read bytes from a file.
 *
 * Reads up to \p bytes from the file into \p dst. Returns the number of
 * bytes actually read, which may be less than \p bytes if the end of
 * the file is reached. Returns 0 if the file is NULL or the read fails.
 * \param f Pointer to an open file.
 * \param dst Destination buffer for the bytes read.
 * \param bytes Number of bytes to read from the file.
 * \param bytes_read Pointer to a variable to receive the number of bytes
 *                   actually read. May be NULL if the caller does not
 *                   need this information.
 * \return Result of the read operation: ATMA_FS_OK, ATMA_FS_EOF, or ATMA_FS_ERROR.
 */
 atma_fs_result atma_fs_read(
    atma_file *f, void *dst, u32 bytes, u32 *bytes_read);

/**
 * \brief Write bytes to a file.
 *
 * Writes \p bytes from \p src into the file. Returns the number of
 * bytes actually written, which is less than \p bytes only when the
 * disk is full or the write fails. Returns 0 if the file is NULL or
 * the write fails.
 *
 * \param f Pointer to an open file.
 * \param src Source buffer for the bytes to write.
 * \param bytes Number of bytes to write to the file.
 * \return Number of bytes actually written, or 0 on error.
 */
u32 atma_fs_write(atma_file *f, const void *src, u32 bytes);

/**
 * \brief Close a file.
 *
 * Releases the backend's resources for the file. \p f is no longer
 * valid after the call; passing NULL is a no-op.
 *
 * \param f Pointer to an open file, or NULL.
 */
void atma_fs_close(atma_file *f);

#endif
