/* SPDX-License-Identifier: MPL-2.0 */
/* Shared POSIX-image opening for host BFS administration commands. */

#ifndef BFS_HOST_COMMON_H
#define BFS_HOST_COMMON_H

#include "bfs_bio.h"
#include "bfs_diagnostics.h"

bfs_bio_t *bfs_host_open_bfs_image(const char *path, bool writable,
                                    bfs_err_t *error,
                                    char diagnostic[BFS_FORMAT_ERROR_MAX]);
/* Formats a regular image. A BFS volume already on the image (current or an
 * older format) is replaced only with force; a newer format is never replaced. */
int bfs_host_format_image(const char *path, uint32_t block_size, const char *label,
                          bool force);
int bfs_host_check_image(const char *path, bool repair);
/* Short English text for a core error code, for command-line messages. */
const char *bfs_host_error_text(bfs_err_t error);
/* Writes "PREFIX SUBJECT: error text" and a newline to stderr. */
void bfs_host_report(const char *prefix, const char *subject, bfs_err_t error);

#endif /* BFS_HOST_COMMON_H */
