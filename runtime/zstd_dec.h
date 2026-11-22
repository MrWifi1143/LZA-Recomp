// The Zstandard decoder (third_party/zstd: zstd 1.5.7's lib/common + lib/decompress, BSD licence), compiled once in
// runtime/zstd_dec.c, for runtime/nup.c. Its functions are hidden: the app is linked -rdynamic, and the graphics
// drivers' own libzstd (Mesa's shader cache) must not bind to this decoder-only copy.
#pragma once
#if !defined(_WIN32)
#define ZSTDLIB_VISIBLE __attribute__((visibility("hidden")))
#define ZSTDERRORLIB_VISIBLE __attribute__((visibility("hidden")))
#endif
#include "zstd/lib/zstd.h"
