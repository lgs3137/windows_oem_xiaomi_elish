/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#if defined(_KERNEL_MODE)
typedef SIZE_T ELISH_MEMORY_SIZE;
typedef UCHAR ELISH_MEMORY_BYTE;
typedef ULONGLONG ELISH_MEMORY_WORD;
typedef ULONG_PTR ELISH_MEMORY_ADDRESS;
#else
#include <stddef.h>
#include <stdint.h>
typedef size_t ELISH_MEMORY_SIZE;
typedef uint8_t ELISH_MEMORY_BYTE;
typedef uint64_t ELISH_MEMORY_WORD;
typedef uintptr_t ELISH_MEMORY_ADDRESS;
#endif
/* Volatile stores must cover the entire range. Shared buffers are normally
 * page aligned; handle arbitrary head/tail bytes without an unaligned access.
 * Use full-width stores to avoid one noncached transaction per byte on ARM64.
 * The caller retains its DMA synchronization and memory barriers. */
static void ElishClearSharedMemory(void *memory,ELISH_MEMORY_SIZE bytes)
{
    volatile ELISH_MEMORY_BYTE *p=(volatile ELISH_MEMORY_BYTE *)memory;
    while(bytes&&((ELISH_MEMORY_ADDRESS)p&7u)){*p++=0;--bytes;}
    while(bytes>=8u){*(volatile ELISH_MEMORY_WORD *)p=0;p+=8;bytes-=8;}
    while(bytes){*p++=0;--bytes;}
}
