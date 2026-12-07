#!/bin/sh
# run.sh [seconds per fuzzer, default 600] [jobs, default 4]: builds both libFuzzer harnesses (clang, ASan + UBSan) into
# build/fuzz and runs them; crashes land in build/fuzz/crash-* (repro: build/fuzz/fuzz_udp <file>). From the repo root.
set -e
T=${1:-600}; J=${2:-4}; B=build/fuzz
mkdir -p $B/corpus-udp $B/corpus-acct
INC="-Ithird_party/mbedtls/include -Ithird_party/mbedtls -Ithird_party/mbedtls/library -DMBEDTLS_CONFIG_FILE=\"lza_mbedtls_config.h\" -Iruntime -Ithird_party -Icontrib/lzaserver"
SAN="-g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined"
if [ ! -f $B/libmbedtls-fz.a ]; then
    mkdir -p $B/mbed
    for f in third_party/mbedtls/library/*.c; do clang -O1 -g $INC -c $f -o $B/mbed/$(basename $f .c).o & done; wait
    llvm-ar rcs $B/libmbedtls-fz.a $B/mbed/*.o
fi
clang $SAN $INC -DLZA_FUZZ contrib/lzaserver/fuzz/fuzz_udp.c contrib/lzaserver/lzaserver_accounts.c third_party/monocypher/monocypher.c $B/libmbedtls-fz.a -o $B/fuzz_udp -lpthread -lm
clang $SAN $INC -DLZA_FUZZ contrib/lzaserver/fuzz/fuzz_accounts.c third_party/monocypher/monocypher.c $B/libmbedtls-fz.a -o $B/fuzz_accounts -lpthread -lm
python3 contrib/lzaserver/fuzz/seeds.py $B/corpus-udp $B/corpus-acct
cd $B
./fuzz_udp -max_total_time=$T -jobs=$J -workers=$J -max_len=4096 -print_final_stats=1 corpus-udp > udp.log 2>&1 || echo "fuzz_udp stopped: see $B/udp.log / fuzz-*.log"
./fuzz_accounts -max_total_time=$T -jobs=$J -workers=$J -max_len=8192 -rss_limit_mb=4096 -print_final_stats=1 corpus-acct > acct.log 2>&1 || echo "fuzz_accounts stopped: see $B/acct.log"
ls crash-* leak-* timeout-* 2>/dev/null || echo "no crashes"
