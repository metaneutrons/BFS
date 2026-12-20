/* SPDX-License-Identifier: MPL-2.0 */
/* Host test model, independent of the target ABI. */
#ifndef TEST_BIO_IO_H
#define TEST_BIO_IO_H
#include <exec/types.h>
#define CMD_READ 2
#define CMD_WRITE 3
#define CMD_UPDATE 4
struct IORequest {
    UWORD io_Command;
    LONG io_Error;
    // cppcheck-suppress unusedStructMember
    void *io_Data;
    ULONG io_Length, io_Offset, io_Actual;
};
struct IOExtTD { struct IORequest iotd_Req; };
#endif
