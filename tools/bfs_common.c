/* SPDX-License-Identifier: MPL-2.0 */

#include <exec/types.h>
#include <dos/dosextens.h>
#include <proto/dos.h>

#include "bfs_command.h"
#include "../include/bfs_dos_name.h"
#include "../include/bfs_types.h"

static int output_failed;
static int mutation_completed;

static int text_length(const char *text)
{
    int length = 0;
    while (text[length]) length++;
    return length;
}

void bfs_put(const char *text)
{
    int length = text_length(text);
    if (output_failed) return;
    if (Write(Output(), (APTR)text, length) != length) output_failed = 1;
}

void bfs_output_reset(void)
{
    output_failed = 0;
    mutation_completed = 0;
}

int bfs_output_failed(void)
{
    return output_failed;
}

void bfs_note_mutation_completed(void)
{
    mutation_completed = 1;
}

int bfs_mutation_completed(void)
{
    return mutation_completed;
}

void bfs_putnum(LONG value)
{
    char buffer[12], *cursor = buffer + sizeof(buffer) - 1;
    ULONG magnitude;

    *cursor = 0;
    if (value < 0) magnitude = (ULONG)(-(value + 1)) + 1;
    else magnitude = (ULONG)value;
    do {
        *--cursor = (char)('0' + (magnitude % 10));
        magnitude /= 10;
    } while (magnitude != 0);
    if (value < 0) *--cursor = '-';
    bfs_put(cursor);
}

void bfs_putu64(unsigned long long value, int width)
{
    char buffer[24], *cursor = buffer + sizeof(buffer) - 1;

    *cursor = 0;
    do {
        *--cursor = (char)('0' + (value % 10));
        value /= 10;
    } while (value != 0);
    while (width-- > text_length(cursor)) bfs_put(" ");
    bfs_put(cursor);
}

void bfs_putpad(const char *text, int width)
{
    int padding = width - text_length(text);
    bfs_put(text);
    while (padding-- > 0) bfs_put(" ");
}

void bfs_copy(void *destination, const void *source, int length)
{
    UBYTE *out = (UBYTE *)destination;
    const UBYTE *in = (const UBYTE *)source;

    while (length-- > 0) *out++ = *in++;
}

int bfs_equal_nocase(const char *left, const char *right)
{
    while (*left && *right) {
        char a = (*left >= 'a' && *left <= 'z') ? *left - 32 : *left;
        char b = (*right >= 'a' && *right <= 'z') ? *right - 32 : *right;
        if (a != b) return 0;
        left++;
        right++;
    }
    return *left == *right;
}

int bfs_build_name_bstr(UBYTE *destination, const char *name)
{
    int length = text_length(name);

    if (length < 1 || length >= 32) return 0;
    return bfs_dos_name_encode(destination, BFS_NAME_BSTR_MAX + 3,
                               (const UBYTE *)name, (unsigned)length);
}

UBYTE *bfs_bstr_bytes(bfs_bstr_t *bstr)
{
    bfs_cli_uword_t address = (bfs_cli_uword_t)(APTR)bstr->storage;

    /* MKBADDR shifts two low bits; stack byte arrays do not guarantee them. */
    return (UBYTE *)((address + 3) & ~3UL);
}

int bfs_contains_slash(const char *text)
{
    while (*text) {
        if (*text++ == '/') return 1;
    }
    return 0;
}

int bfs_mounted_bfs(struct MsgPort *port, struct InfoData *info, int *packet_ok)
{
    *packet_ok = DoPkt(port, ACTION_DISK_INFO, BFS_CLI_PTR(MKBADDR(info)), 0, 0, 0, 0) != 0;
    return *packet_ok && (ULONG)info->id_DiskType == BFS_SB_MAGIC;
}

void bfs_volume_name(const struct InfoData *info, char *name, int capacity)
{
    struct DosList *volume = (struct DosList *)BADDR(info->id_VolumeNode);
    const UBYTE *bstr;
    int length = 0;

    name[0] = 0;
    if (!volume) return;
    LockDosList(LDF_VOLUMES | LDF_READ);
    bstr = (const UBYTE *)BADDR(volume->dol_Name);
    if (bstr) {
        length = (int)bfs_dos_name_length(bstr, (unsigned)capacity);
        if (length > capacity - 1) length = capacity - 1;
        bfs_copy(name, bfs_dos_name_text(bstr), length);
    }
    name[length] = 0;
    UnLockDosList(LDF_VOLUMES | LDF_READ);
}
