#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "errors.h"

// Placement of data and code in the GBA's memories. On other platforms they do nothing.
//   BM_EWRAM_BSS   zero-initialised data in EWRAM (large tables that are not used every cycle)
//   BM_GBA_EWRAM_BSS  the same on the GBA only, whose IWRAM is full; elsewhere (the SNES's
//                  first bank) in the quick RAM: lists used every frame, but not in a tight loop
//   BM_IWRAM_DATA  initialised data in IWRAM (small, hot data)
//   BM_IWRAM_CODE  a function compiled as ARM code and run from IWRAM (hot loops)
#if defined(BM_PLATFORM_GBA)
#  define BM_EWRAM_BSS  __attribute__((section(".sbss")))
#  define BM_GBA_EWRAM_BSS BM_EWRAM_BSS
#  define BM_IWRAM_DATA __attribute__((section(".iwram.data")))
// Optimised for speed whatever the rest of the build does (the images are built for size).
#  define BM_IWRAM_CODE __attribute__((section(".iwram.text"), target("arm"), noinline, optimize("O2")))
// In IWRAM as Thumb code, built for size: about half as large as BM_IWRAM_CODE and still far
// quicker than from ROM or EWRAM (what is not run often enough for ARM code's room).
#  define BM_IWRAM_THUMB __attribute__((section(".iwram.text"), target("thumb"), noinline, optimize("Os")))
#elif defined(BM_PLATFORM_SNES)
// The SNES has two 64 KB banks of RAM; the large tables go into the second one.
#  define BM_EWRAM_BSS  __attribute__((section(".bss7f")))
#  define BM_GBA_EWRAM_BSS
#  define BM_IWRAM_DATA
#  define BM_IWRAM_CODE
#  define BM_IWRAM_THUMB
#else
#  define BM_EWRAM_BSS
#  define BM_GBA_EWRAM_BSS
#  define BM_IWRAM_DATA
#  define BM_IWRAM_CODE
#  define BM_IWRAM_THUMB
#endif

typedef int BmResult;
typedef uint32_t BmFlags;
typedef uint32_t BmDeviceSize;

typedef struct BmPhysicalDevice *BmPhysicalDeviceHandle;
typedef struct BmDevice *BmDeviceHandle;
typedef struct BmDeviceMemoryPrivate *BmDeviceMemoryHandle;

typedef enum
{
  BM_STRUCTURE_TYPE_MEMORY_DOMAIN = 0,
  BM_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO = BM_STRUCTURE_TYPE_MEMORY_DOMAIN,
  BM_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,

  BM_STRUCTURE_TYPE_TILEMAP_DOMAIN = 1000,
  BM_STRUCTURE_TYPE_TILEMAP_CREATE_INFO,
} BmStructureType;

typedef struct BmExtent3D
{
  uint32_t width;
  uint32_t height;
  uint32_t depth;
} BmExtent3D;

extern BmDeviceHandle g_defaultDevice;
extern BmDeviceMemoryHandle g_defaultMemory;
