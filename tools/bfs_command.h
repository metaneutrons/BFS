/* SPDX-License-Identifier: MPL-2.0 */
/* Shared declarations for the AmigaOS BFS administration command. */

#ifndef BFS_COMMAND_H
#define BFS_COMMAND_H

#include <exec/types.h>
#include <dos/dos.h>
#include <exec/ports.h>

#include "dos_string.h"

#ifdef BFS_AROS
typedef SIPTR bfs_cli_word_t;
typedef IPTR bfs_cli_uword_t;
#else
typedef LONG bfs_cli_word_t;
typedef ULONG bfs_cli_uword_t;
#endif
#define BFS_CLI_PTR(value) ((bfs_cli_word_t)(value))

#define BFS_NAME_BSTR_MAX 34
#define BFS_SNAPSHOT_ENTRY_META_OFFSET 260
#define BFS_CLI_OUTPUT_FAILURE 21
#define BFS_CLI_MUTATION_OUTPUT_FAILURE 22

typedef struct {
    UBYTE storage[BFS_NAME_BSTR_MAX + 3];
} bfs_bstr_t;

void bfs_put(const char *text);
void bfs_output_reset(void);
int bfs_output_failed(void);
void bfs_note_mutation_completed(void);
int bfs_mutation_completed(void);
void bfs_putnum(LONG value);
void bfs_putu64(unsigned long long value, int width);
void bfs_putpad(const char *text, int width);
void bfs_copy(void *destination, const void *source, int length);
int bfs_equal_nocase(const char *left, const char *right);
int bfs_build_name_bstr(UBYTE *destination, const char *name);
UBYTE *bfs_bstr_bytes(bfs_bstr_t *bstr);
int bfs_contains_slash(const char *text);
/* Fills info with ACTION_DISK_INFO. Returns 1 when the drive holds a mounted
 * BFS volume, 0 otherwise; *packet_ok tells whether the packet succeeded. */
int bfs_mounted_bfs(struct MsgPort *port, struct InfoData *info, int *packet_ok);
/* Copies the volume name of info into name (at least 32 bytes). */
void bfs_volume_name(const struct InfoData *info, char *name, int capacity);

int bfs_format_command(const char *drive, const char *name, int force);
int bfs_snapshot_command(const char *operation, const char *drive,
                         const char *name, const char *option);
int bfs_check_command(const char *drive);
int bfs_info_command(const char *drive);
int bfs_commit_command(const char *drive, const char *mode);

#endif
