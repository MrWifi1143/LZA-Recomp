#!/bin/sh
# run.sh [seconds per fuzzer, default 600] [jobs, default 4]: builds both libFuzzer harnesses (clang, ASan + UBSan) into
# <root>/build/fuzz and runs them; crashes land there as crash-* (repro: build/fuzz/fuzz_udp <file>). Either layout
# (the recomps' repository or the server's own: ../build.sh).
set -e
F=$(cd "$(dirname "$0")" && pwd); D=$(cd "$F/.." && pwd)
if [ -f "$D/../../runtime/acct_proto.h" ]; then ROOT=$(cd "$D/../.." && pwd); PROTO=$ROOT/runtime; TP=$ROOT/third_party
else ROOT=$D; PROTO=$D; TP=$D/third_party; fi
cd "$ROOT"
T=${1:-600}; J=${2:-4}; B=$ROOT/build/fuzz
mkdir -p $B/corpus-udp $B/corpus-acct
INC="-I$TP/mbedtls/include -I$TP/mbedtls -I$TP/mbedtls/library -DMBEDTLS_CONFIG_FILE=\"lza_mbedtls_config.h\" -I$PROTO -I$TP -I$D"
SAN="-g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined"
if [ ! -f $B/libmbedtls-fz.a ]; then
    mkdir -p $B/mbed
    for f in $TP/mbedtls/library/*.c; do clang -O1 -g $INC -c $f -o $B/mbed/$(basename $f .c).o & done; wait
    llvm-ar rcs $B/libmbedtls-fz.a $B/mbed/*.o
fi
clang $SAN $INC -DLZA_FUZZ $F/fuzz_udp.c $D/lzaserver_accounts.c $TP/monocypher/monocypher.c $B/libmbedtls-fz.a -o $B/fuzz_udp -lpthread -lm
clang $SAN $INC -DLZA_FUZZ $F/fuzz_accounts.c $TP/monocypher/monocypher.c $B/libmbedtls-fz.a -o $B/fuzz_accounts -lpthread -lm
python3 $F/seeds.py $B/corpus-udp $B/corpus-acct
cd $B
./fuzz_udp -max_total_time=$T -jobs=$J -workers=$J -max_len=4096 -print_final_stats=1 corpus-udp > udp.log 2>&1 || echo "fuzz_udp stopped: see $B/udp.log / fuzz-*.log"
./fuzz_accounts -max_total_time=$T -jobs=$J -workers=$J -max_len=8192 -rss_limit_mb=4096 -print_final_stats=1 corpus-acct > acct.log 2>&1 || echo "fuzz_accounts stopped: see $B/acct.log"
ls crash-* leak-* timeout-* 2>/dev/null || echo "no crashes"
