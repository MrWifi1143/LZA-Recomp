#!/bin/sh
# build-dist.sh: lzaserver as one self-contained file per OS (no libraries to install), packed for a release:
#   build/dist/lzaserver-linux-x86_64.tar.gz    (static, musl: any Linux distribution, Docker FROM scratch, AMP)
#   build/dist/lzaserver-linux-arm64.tar.gz     (static: Raspberry Pi 4/5 64-bit, ARM VPS)
#   build/dist/lzaserver-windows-x86_64.zip     (lzaserver.exe)
# Each holds the binary, README.txt and the licences, at the top of the archive (no folder: AMP and Docker unpack it as
# is - make a folder for it yourself). The first start writes lzaserver.ini next to where it runs.
# Needs zig (https://ziglang.org, 0.12 or newer; ZIG=/path/to/zig) - it cross-compiles for all three from one PC.
# Run from the repository root: sh contrib/lzaserver/build-dist.sh [targets...]
set -e
ZIG=${ZIG:-zig}
OUT=build/dist
TARGETS=${*:-"linux-x86_64 linux-arm64 windows-x86_64"}
command -v "$ZIG" >/dev/null 2>&1 || { echo "zig not found (ZIG=/path/to/zig)"; exit 1; }
mkdir -p "$OUT"
SRC="contrib/lzaserver/lzaserver.c contrib/lzaserver/lzaserver_accounts.c third_party/monocypher/monocypher.c third_party/mbedtls/library/*.c"
FLAGS="-O2 -Ithird_party/mbedtls/include -Ithird_party/mbedtls -Ithird_party/mbedtls/library -DMBEDTLS_CONFIG_FILE=\"lza_mbedtls_config.h\" -Iruntime -Ithird_party"
for t in $TARGETS; do
    case $t in
    linux-x86_64) zt=x86_64-linux-musl; exe=lzaserver; libs="-static -s -lpthread" ;;
    linux-arm64) zt=aarch64-linux-musl; exe=lzaserver; libs="-static -s -lpthread" ;;
    windows-x86_64) zt=x86_64-windows-gnu; exe=lzaserver.exe; libs="-lws2_32 -lbcrypt" ;;
    *) echo "unknown target $t"; exit 1 ;;
    esac
    d="$OUT/lzaserver-$t"
    rm -rf "$d"; mkdir -p "$d"
    echo "== $t"
    # shellcheck disable=SC2086
    "$ZIG" cc -target $zt $FLAGS $SRC -o "$d/$exe" $libs
    cp contrib/lzaserver/dist-README.txt "$d/README.txt"
    cp third_party/mbedtls/LICENSE "$d/LICENSE-mbedtls.txt"
    cp third_party/monocypher/LICENCE.md "$d/LICENSE-monocypher.md"
    cp LICENSE "$d/LICENSE.txt"
    rm -f "$d"/*.pdb "$d"/*.lib
    if [ "$t" = windows-x86_64 ]; then
        (cd "$d" && rm -f "../lzaserver-$t.zip" && python3 -c "import shutil; shutil.make_archive('../lzaserver-$t', 'zip', '.')")
    else
        (cd "$d" && tar -czf "../lzaserver-$t.tar.gz" .)
    fi
done
ls -la "$OUT"
