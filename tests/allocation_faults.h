/* SPDX-License-Identifier: MPL-2.0 */
/* Included only by the allocation failure matrix. */
#ifndef BFS_TEST_ALLOCATION_FAULTS_H
#define BFS_TEST_ALLOCATION_FAULTS_H
#include <stdlib.h>
void *test_checked_malloc(size_t size);
void *test_checked_calloc(size_t count, size_t size);
#define malloc test_checked_malloc
#define calloc test_checked_calloc
#endif
