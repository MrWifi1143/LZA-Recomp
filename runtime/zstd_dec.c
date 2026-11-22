// The Zstandard decoder (runtime/zstd_dec.h): zstd's own sources, as its single-file decoder
// (build/single_file_libs/zstddeclib-in.c) puts them together - the same settings, the files included in place.
#include "zstd_dec.h"

// (the C library's headers first, outside the hidden block: a hidden declaration of malloc would make every
// reference to it hidden at link time, and libc's then unusable)
#include <assert.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#elif defined(__aarch64__)
#include <arm_neon.h>
#endif

#pragma GCC visibility push(hidden)
#define DEBUGLEVEL 0
#define MEM_MODULE
#undef XXH_NAMESPACE
#define XXH_NAMESPACE ZSTD_
#undef XXH_PRIVATE_API
#define XXH_PRIVATE_API
#undef XXH_INLINE_ALL
#define XXH_INLINE_ALL
#define ZSTD_LEGACY_SUPPORT 0
#define ZSTD_STRIP_ERROR_STRINGS
#define ZSTD_TRACE 0
#define ZSTD_DISABLE_ASM 1  // (no huf_decompress_amd64.S: the C loops, on every platform the same)

#define ZSTD_DEPS_NEED_MALLOC
#include "zstd/lib/common/zstd_deps.h"

#include "zstd/lib/common/debug.c"
#include "zstd/lib/common/entropy_common.c"
#include "zstd/lib/common/error_private.c"
#include "zstd/lib/common/fse_decompress.c"
#include "zstd/lib/common/zstd_common.c"

#include "zstd/lib/decompress/huf_decompress.c"
#include "zstd/lib/decompress/zstd_ddict.c"
#include "zstd/lib/decompress/zstd_decompress.c"
#include "zstd/lib/decompress/zstd_decompress_block.c"
#pragma GCC visibility pop
