/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file fs.h
 * \brief Filesystem seam: file I/O, directory listing and the engine's
 *        virtual filesystem.
 *
 * The engine's virtual filesystem is a flat namespace of files, each
 * with a name and a byte array. The engine owns the namespace and
 * provides the file I/O API; backends provide the storage and
 * implement the API. The engine never opens files directly on the host
 * filesystem, nor does it know about directories or paths.
 */

#ifndef ATMA_FS_H
#define ATMA_FS_H

/**
 * \brief File handle type.
 *
 * The engine never reads or writes files directly; it uses the
 * atma_file API. The backend implements the file I/O primitives and
 * provides the storage. The engine never knows about directories or
 * paths, only a flat namespace of files.
 */

#include "types.h"

typedef struct atma_file atma_file;

/**
 * \brief Open a file for reading.
 *
 * Returns NULL if the file does not exist or cannot be opened. The
 * returned file is read-only; the engine never writes files. The
 * returned file is closed with atma_fs_close().
 *
 * \param path File name in the engine's virtual filesystem.
 * \return Pointer to an open file, or NULL on error.
 */
atma_file *atma_fs_open(const char *path);

/**
 * \brief Determine the size of a file.
 *
 * Returns the file's size in bytes, or 0 if the file is NULL or cannot
 * be read.
 *
 * \param f Pointer to an open file.
 * \return Size of the file in bytes, or 0 on error.
 */
u32 atma_fs_size(atma_file *f);

/**
 * \brief Read bytes from a file.
 *
 * Reads up to \p bytes from the file into \p dst. Returns the number of
 * bytes actually read, which may be less than \p bytes if the file is
 * smaller or if the read hits EOF. Returns 0 if the file is NULL or
 * cannot be read.
 *
 * \param f Pointer to an open file.
 * \param dst Destination buffer for the read bytes.
 * \param bytes Number of bytes to read from the file.
 * \return Number of bytes actually read, or 0 on error.
 */
u32 atma_fs_read(atma_file *f, void *dst, u32 bytes);

/**
 * \brief Write bytes to a file.
 *
 * Writes up to \p bytes from \p src into the file. Returns the number of
 * bytes actually written, which may be less than \p bytes if the file is
 * smaller or if the write hits EOF. Returns 0 if the file is NULL or
 * cannot be written.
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
 * Closes the file and releases any resources associated with it. After
 * calling this function, the file pointer is no longer valid and should
 * not be used.
 *
 * \param f Pointer to an open file to be closed.
 */
void atma_fs_close(atma_file *f);

#endif
