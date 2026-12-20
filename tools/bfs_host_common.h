/* SPDX-License-Identifier: MPL-2.0 */
/* Shared POSIX-image opening for host BFS administration commands. */

#ifndef BFS_HOST_COMMON_H
#define BFS_HOST_COMMON_H

#include "bfs_bio.h"
#include "bfs_diagnostics.h"

#define BFS_HOST_EXIT_OUTPUT_FAILURE 3
#define BFS_HOST_EXIT_MUTATION_OUTPUT_FAILURE 4
#define BFS_HOST_EXIT_CHECK_INCOMPLETE 5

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
/* Report the original POSIX cause when an image cannot be opened. */
void bfs_host_report_open_failure(const char *path, bool writable, int system_error);
/* Mark a filesystem mutation that completed before the command's output. */
void bfs_host_note_mutation_completed(void);
/* Flush stdout and return a distinct status when command output failed. */
int bfs_host_finish_command(int command_status);

#endif /* BFS_HOST_COMMON_H */
