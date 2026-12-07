#!/bin/sh
# build-dist.sh: lzaserver as one self-contained file per OS (no libraries to install), packed for a release of the
# server's own repository (MrWifi1143/LZA-Server):
#   <out>/lzaserver-<ver>-linux-x86_64.tar.gz    (static, musl: any Linux distribution, Docker, AMP)
#   <out>/lzaserver-<ver>-linux-arm64.tar.gz     (static: Raspberry Pi 4/5 64-bit, ARM VPS)
#   <out>/lzaserver-<ver>-windows-x86_64.zip     (lzaserver.exe)
# <ver> = SERVER_VERSION in lzaserver.c. Each archive holds the binary, README.txt and the licences at its top (no
# folder: AMP and Docker unpack it as is - make a folder for it yourself). The first start writes lzaserver.ini where
# it runs. Needs zig (https://ziglang.org, 0.12 or newer; ZIG=/path/to/zig): it cross-compiles all three from one PC.
# Works in both layouts (the recomps' repository: contrib/lzaserver; its own repository: build.sh explains).
#   sh build-dist.sh [targets...]          (OUT=<folder>, default <root>/build/dist)
set -e
ZIG=${ZIG:-zig}
D=$(cd "$(dirname "$0")" && pwd)
if [ -f "$D/../../runtime/acct_proto.h" ]; then ROOT=$(cd "$D/../.." && pwd); PROTO="$ROOT/runtime"; TP="$ROOT/third_party"
else ROOT="$D"; PROTO="$D"; TP="$D/third_party"; fi
OUT=${OUT:-$ROOT/build/dist}
VER=$(sed -n 's/^#define SERVER_VERSION "\([^"]*\)".*/\1/p' "$D/lzaserver.c")
TARGETS=${*:-"linux-x86_64 linux-arm64 windows-x86_64"}
command -v "$ZIG" >/dev/null 2>&1 || { echo "zig not found (ZIG=/path/to/zig)"; exit 1; }
mkdir -p "$OUT"
SRC="$D/lzaserver.c $D/lzaserver_accounts.c $TP/monocypher/monocypher.c $TP/mbedtls/library/*.c"
FLAGS="-O2 -I$TP/mbedtls/include -I$TP/mbedtls -I$TP/mbedtls/library -DMBEDTLS_CONFIG_FILE=\"lza_mbedtls_config.h\" -I$PROTO -I$TP"
for t in $TARGETS; do
    case $t in
    linux-x86_64) zt=x86_64-linux-musl; exe=lzaserver; libs="-static -s -lpthread" ;;
    linux-arm64) zt=aarch64-linux-musl; exe=lzaserver; libs="-static -s -lpthread" ;;
    windows-x86_64) zt=x86_64-windows-gnu; exe=lzaserver.exe; libs="-lws2_32 -lbcrypt" ;;
    *) echo "unknown target $t"; exit 1 ;;
    esac
    name="lzaserver-$VER-$t"
    d="$OUT/$name"
    rm -rf "$d"; mkdir -p "$d"
    echo "== $name"
    # shellcheck disable=SC2086
    "$ZIG" cc -target $zt $FLAGS $SRC -o "$d/$exe" $libs
    cp "$D/dist-README.txt" "$d/README.txt"
    cp "$TP/mbedtls/LICENSE" "$d/LICENSE-mbedtls.txt"
    cp "$TP/monocypher/LICENCE.md" "$d/LICENSE-monocypher.md"
    cp "$ROOT/LICENSE" "$d/LICENSE.txt"
    rm -f "$d"/*.pdb "$d"/*.lib
    if [ "$t" = windows-x86_64 ]; then
        (cd "$d" && rm -f "../$name.zip" && python3 -c "import shutil; shutil.make_archive('../$name', 'zip', '.')")
    else
        (cd "$d" && tar -czf "../$name.tar.gz" .)
    fi
done
(cd "$OUT" && sha256sum lzaserver-"$VER"-*.tar.gz lzaserver-"$VER"-*.zip 2>/dev/null > "lzaserver-$VER-sha256.txt" || true)
ls -la "$OUT"
