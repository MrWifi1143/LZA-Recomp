#!/bin/sh
# split-repo.sh <dest>: lays out the server's own repository (MrWifi1143/LZA-Server) from the recomps' repository - the
# server is developed here (it shares runtime/acct_proto.h and the vendored Mbed TLS / Monocypher with the game) and
# copied out for its releases. <dest> gets (a fresh folder, or an existing checkout of that repo: files replaced):
#   lzaserver.c lzaserver_accounts.c lzaserver_accounts.h acct_proto.h     the server (acct_proto.h from runtime/)
#   build.sh build-dist.sh Dockerfile lzaserver.service amp/ fuzz/        building, hosting, AMP, fuzzing
#   README.md docs/server-guide.md dist-README.txt LICENSE THIRD-PARTY.md  (the guide from docs/)
#   third_party/mbedtls third_party/monocypher                            (as vendored here)
# build.sh / build-dist.sh / fuzz/run.sh / the Dockerfile work in both layouts. Run from anywhere; nothing is pushed.
set -e
[ -n "$1" ] || { echo "split-repo.sh <dest>"; exit 2; }
D=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$D/../.." && pwd)
[ -f "$ROOT/runtime/acct_proto.h" ] || { echo "run it from the recomps' repository (contrib/lzaserver)"; exit 1; }
mkdir -p "$1"
DEST=$(cd "$1" && pwd)
for f in lzaserver.c lzaserver_accounts.c lzaserver_accounts.h build.sh build-dist.sh Dockerfile lzaserver.service \
         dist-README.txt README.md; do cp "$D/$f" "$DEST/$f"; done
cp "$ROOT/runtime/acct_proto.h" "$DEST/acct_proto.h"
rm -rf "$DEST/amp" "$DEST/fuzz" "$DEST/third_party"
cp -r "$D/amp" "$D/fuzz" "$DEST/"
mkdir -p "$DEST/docs" "$DEST/third_party"
cp "$ROOT/docs/server-guide.md" "$DEST/docs/server-guide.md"
cp -r "$ROOT/third_party/mbedtls" "$ROOT/third_party/monocypher" "$DEST/third_party/"
cp "$ROOT/LICENSE" "$DEST/LICENSE"
cat > "$DEST/THIRD-PARTY.md" <<'EOT'
# Third-party code
- Mbed TLS (third_party/mbedtls) - Apache-2.0 OR GPL-2.0-or-later: third_party/mbedtls/LICENSE
- Monocypher (third_party/monocypher) - BSD-2-Clause OR CC0-1.0: third_party/monocypher/LICENCE.md
EOT
cat > "$DEST/.gitignore" <<'EOT'
build/
lzaserver-data/
lzaserver.ini
EOT
# (in this layout the guide's links point inside the repository)
sed -i 's|(\.\./\.\./docs/server-guide.md)|(docs/server-guide.md)|g' "$DEST/README.md"
echo "laid out in $DEST: sh build.sh (this PC) / ZIG=... sh build-dist.sh (release archives) / docker build -t lzaserver ."
