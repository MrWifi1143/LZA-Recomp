#!/bin/sh
# build.sh: lzaserver for this computer (Linux / macOS / BSD with a C compiler): build/lzaserver. The sources live in
# two layouts and this script finds both:
#   - in the recomps' repository: contrib/lzaserver/ (this folder), runtime/acct_proto.h, third_party/{mbedtls,monocypher}
#   - in its own repository (MrWifi1143/LZA-Server, made by split-repo.sh): everything at the top, third_party/ beside it
# CC=clang / OUT=dir as you like. For one static file per OS (releases): build-dist.sh.
set -e
D=$(cd "$(dirname "$0")" && pwd)
if [ -f "$D/../../runtime/acct_proto.h" ]; then ROOT=$(cd "$D/../.." && pwd); PROTO="$ROOT/runtime"; TP="$ROOT/third_party"
else ROOT="$D"; PROTO="$D"; TP="$D/third_party"; fi
OUT=${OUT:-$ROOT/build}
mkdir -p "$OUT"
${CC:-cc} -O2 -Wall -I"$TP/mbedtls/include" -I"$TP/mbedtls" -I"$TP/mbedtls/library" '-DMBEDTLS_CONFIG_FILE="lza_mbedtls_config.h"' \
    -I"$PROTO" -I"$TP" "$D/lzaserver.c" "$D/lzaserver_accounts.c" "$TP/monocypher/monocypher.c" "$TP"/mbedtls/library/*.c \
    -o "$OUT/lzaserver" ${LDFLAGS:-} -lpthread
echo "$OUT/lzaserver"
