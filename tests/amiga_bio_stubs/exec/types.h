/* SPDX-License-Identifier: MPL-2.0 */
/* Host test model, independent of the target ABI. */
#ifndef TEST_BIO_TYPES_H
#define TEST_BIO_TYPES_H
#include <stdint.h>
typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
struct MsgPort {
    // cppcheck-suppress unusedStructMember
    int unused;
};
#endif
