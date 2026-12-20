/* SPDX-License-Identifier: MPL-2.0 */
/* Host test model, independent of the target ABI. */
#include <exec/io.h>
LONG DoIO(struct IORequest *request);
void *AllocMem(ULONG bytes, ULONG flags);
void FreeMem(void *memory, ULONG bytes);
