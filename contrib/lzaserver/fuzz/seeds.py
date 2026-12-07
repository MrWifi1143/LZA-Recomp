#!/usr/bin/env python3
# seeds.py <udp dir> <accounts dir>: starting inputs for the two fuzzers (valid packets / requests)
import os, struct, sys
U, A = sys.argv[1], sys.argv[2]
os.makedirs(U, exist_ok=True); os.makedirs(A, exist_ok=True)
def pk(p, meta=0x08, last=0xC0):
    p = p + bytes([last]); return struct.pack('<B', len(p) & 0xff) + bytes([((len(p) >> 8) & 7) | meta]) + p
ida, idb = struct.pack('<Q', 0x1111), struct.pack('<Q', 0x2222)
def hello(i, g=2, addr=0): return pk(b'H\x01' + i + bytes([g]) + bytes(8), last=0xC0 | addr)
seeds = {
 'hello': b'\x02' + hello(ida) + hello(ida),
 'world': b'\x02' + hello(ida) + hello(ida) + hello(idb, addr=1) + hello(idb, addr=1) + pk(b'W' + ida + b'\x01') + pk(b'W' + idb + b'\x01', last=0xC1) + pk(b'X' + ida + b'\x02' + bytes(15) + struct.pack('<fff', 1, 2, 3) + bytes(8)),
 'team': b'\x00' + hello(ida) + hello(ida) + hello(idb, addr=1) + hello(idb, addr=1) + pk(b'T' + ida + b'C') + pk(b'T' + idb + b'JAAAAAA', last=0xC1) + pk(b'T' + ida + b'D' + b'xyz') + pk(b'T' + ida + b'L' + idb) + pk(b'L' + ida + b'TAAAAAA#') + pk(b'T' + idb + b'Q', last=0xC1),
 'lobby': b'\x00' + hello(ida) + hello(ida) + hello(idb, addr=1) + hello(idb, addr=1) + pk(b'L' + ida + b'12345678') + pk(b'L' + idb + b'12345678', last=0xC1) + pk(b'P' + ida + b'\x01') + pk(b'D' + idb + ida + b'payload', last=0xC1) + pk(b'L' + ida + b'B0001234'),
 'query': b'\x00' + pk(b'Q\x01' + bytes(62)),
 'auth': b'\x01' + hello(ida) + pk(b'H\x01' + ida + b'\x02' + bytes(8) + bytes(16)),
}
for k, v in seeds.items(): open(f'{U}/{k}', 'wb').write(v)
def req(head, body=b''):
    h = head.encode(); return struct.pack('<II', len(h), len(body)) + h + body
pw = 'password123'.encode().hex()
g = '0100f43008c44000'
blob = b'LZSV' + bytes(60)
a = {
 'create': req(f'CREATE newuser {pw} PC-Linux') + req('WHOAMI @T@'),
 'login': req(f'LOGIN fuzzer {pw} PC-Linux') + req('JOIN @T@') + req('LOGOUT @T@'),
 'saves': req(f'INFO @T@ {g}') + req(f'PUT @T@ {g} 0 1 1700000000 PC-Linux {"a"*64} {"b"*64}', blob) + req(f'LIST @T@ {g}') + req(f'GET @T@ {g} 1'),
 'bad': req('NOPE') + req('PUT x y', b'zz'),
}
for k, v in a.items(): open(f'{A}/{k}', 'wb').write(v)
