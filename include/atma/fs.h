/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file fs.h
 * \brief Filesystem seam: open, size, read, write and close over each
 *        platform's storage.
 */

#ifndef ATMA_FS_H
#define ATMA_FS_H

/**
 * \defgroup fs Filesystem
 * \brief A thin byte-file seam over each platform's storage: stdio on
 *        host, esxDOS on ZX Spectrum Next. The game names files by a
 *        path, and the backend opens, transfers bytes and closes.
 *
 * Paths resolve against the game's data root. On host the data root
 * is the process working directory: atma_fs_open hands the path to
 * fopen unchanged, so the game owns locating its data (run from the
 * data root, or open paths relative to it). On the Next the data root
 * is the .nex file's directory, because the esxDOS current directory
 * when a .nex starts is the directory that file lives in (verified on
 * hardware).
 *
 * There is no virtual filesystem, no directory listing and no path
 * machinery beyond the five calls below. A level loader and a save
 * system need those five calls and no more.
 * @{
 */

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

/** \brief Result of a read operation. */
typedef enum {
    ATMA_FS_OK,         /**< The read supplied the full count. */
    ATMA_FS_EOF,        /**< The read reached the end of the file. */
    ATMA_FS_ERROR       /**< The read failed. */
} atma_fs_result;

/**
 * \brief Open a file in the given access mode.
 *
 * \param path File path, resolved against the game's data root (see
 *        the \ref fs module comment).
 * \param mode Access mode. Pass exactly one of the two values
 *        ATMA_FS_READ and ATMA_FS_WRITE (any other value gives NULL).
 * \return An open file, or NULL on error.
 */
atma_file *atma_fs_open(const char *path, atma_fs_mode mode);

/**
 * \brief Determine the size of a file.
 *
 * The size query does not move the file position. Reads and writes
 * continue from where they were.
 *
 * \param f Pointer to an open file.
 * \return Size of the file in bytes, or 0 if the file is NULL, the
 *         size cannot be determined, or the size exceeds 4 GiB (a
 *         size the u32 return cannot represent).
 */
u32 atma_fs_size(atma_file *f);

/**
 * \brief Read bytes from a file.
 *
 * Reads up to \p bytes from the file into \p dst. The result plus
 * \p *bytes_read together give the outcome. On ATMA_FS_OK,
 * \p *bytes_read equals \p bytes. On ATMA_FS_EOF, the read reached
 * the end of the file: \p *bytes_read is the partial count, possibly
 * 0, and dst holds valid data for that count. On ATMA_FS_ERROR, the
 * read failed. \p *bytes_read may be nonzero, and data counted there
 * is valid.
 *
 * Both EOF and error are sticky: once reported, every later read on
 * the same file reports the same result until someone closes the
 * file. An error can also predate the call (a failed write on the
 * same file, for example). That is why an ATMA_FS_ERROR result can
 * carry a full count of valid data. A read-until-done loop therefore
 * works on the count: process \p *bytes_read bytes, stop when it is
 * 0, fail on ATMA_FS_ERROR.
 *
 * A read with \p bytes == 0 on a valid file returns ATMA_FS_OK with
 * \p *bytes_read == 0 and does not touch dst. dst may be NULL for
 * that case.
 *
 * \param f Pointer to an open file.
 * \param dst Destination buffer for the bytes read.
 * \param bytes Number of bytes to read from the file.
 * \param bytes_read Receives the number of bytes actually read. Must
 *        not be NULL. Without the count, a caller cannot consume a
 *        short read in a way that is safe.
 * \return ATMA_FS_OK, ATMA_FS_EOF, or ATMA_FS_ERROR.
 */
atma_fs_result atma_fs_read(
    atma_file *f, void *dst, u32 bytes, u32 *bytes_read);

/**
 * \brief Write bytes to a file.
 *
 * Writes \p bytes from \p src into the file and returns the number of
 * bytes actually written. Unlike read, write returns only a count: a
 * short write is unambiguously a failure, so no result enum is spent
 * on it. The engine performs no retry and no resumption. A caller
 * that sees a return below \p bytes should close the file and treat
 * the save as failed.
 *
 * A return of 0 also covers a NULL file, a NULL src, and a
 * \p bytes of 0. The zero-byte write is a no-op, not an error.
 *
 * \param f Pointer to an open file.
 * \param src Source buffer for the bytes to write.
 * \param bytes Number of bytes to write to the file.
 * \return Number of bytes actually written.
 */
u32 atma_fs_write(atma_file *f, const void *src, u32 bytes);

/**
 * \brief Close a file.
 *
 * Releases the backend's resources for the file. \p f is no longer
 * valid after the call. Passing NULL is a no-op.
 *
 * \param f Pointer to an open file, or NULL.
 */
void atma_fs_close(atma_file *f);

/** @} */

#endif
