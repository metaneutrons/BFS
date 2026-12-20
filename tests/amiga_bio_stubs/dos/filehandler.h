/* SPDX-License-Identifier: MPL-2.0 */
/* Host test model, independent of the target ABI. */
#ifndef TEST_BIO_FILEHANDLER_H
#define TEST_BIO_FILEHANDLER_H
#include <exec/types.h>
enum { DE_NUMBUFFERS = 11, DE_BUFMEMTYPE, DE_MAXTRANSFER, DE_MASK };
struct DosEnvec {
    ULONG de_TableSize, de_SizeBlock, de_Surfaces, de_BlocksPerTrack;
    ULONG de_LowCyl, de_HighCyl, de_BufMemType, de_MaxTransfer;
    // cppcheck-suppress unusedStructMember
    uintptr_t de_Mask;
};
#endif
