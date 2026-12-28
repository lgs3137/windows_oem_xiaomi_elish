// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdint.h>

// ABI v1 from ElishA650-D3D11-DXVK/a650_d11_abi.h. The UMD retains this
// address until device destruction, independently of the TLS binding.
#define A650_WSI_SHELL_MAGIC       0xA6505753u
#define A650_WSI_SHELL_VERSION     1u
#define A650_WSI_SHELL_MAX_BUFFERS 16u

struct A650WsiShellHook {
   uint32_t magic;
   uint32_t version;
   uint32_t struct_size;
   uint32_t width;
   uint32_t height;
   uint32_t pitch;
   uint32_t size;
   uint32_t bo_offset;
   uint32_t bo_count;
   uint32_t alloc_cursor;
   volatile int32_t current_slot;
   uint32_t gem_bo[A650_WSI_SHELL_MAX_BUFFERS];
   uint32_t alloc_flags;
};

typedef void (__cdecl *PFN_A650D11SetWsiShell)(A650WsiShellHook *);

static_assert(sizeof(A650WsiShellHook) == 112);
static_assert(offsetof(A650WsiShellHook, current_slot) == 40);
static_assert(offsetof(A650WsiShellHook, gem_bo) == 44);
static_assert(offsetof(A650WsiShellHook, alloc_flags) == 108);
