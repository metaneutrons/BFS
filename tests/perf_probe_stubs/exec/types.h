/* SPDX-License-Identifier: MPL-2.0 */
/* Minimal test-only Exec scalar types for the disposable host probe build. */
#ifndef BFS_TEST_EXEC_TYPES_H
#define BFS_TEST_EXEC_TYPES_H

#include <stdint.h>

typedef uint32_t ULONG;
typedef int32_t LONG;
typedef int BOOL;
/* As in the NDK: DOS and Exec names are unsigned char strings. */
typedef const unsigned char *CONST_STRPTR;

#define TRUE 1
#define FALSE 0

#endif
