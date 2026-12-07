# lzaserver - an online server for Link Play

A small server anyone can run so PL:A Recomp / PL:Z-A Recomp players can Link Trade (and, in Z-A, Private Battle) over
the internet without Steam - and, on a `world` server, see each other in the field and team up. Players who enter **the same Link Code** in the same game meet on
the server, and it passes their games' traffic between them - the game's own "Nearby" play, carried over the internet.

It is not Nintendo's online service and doesn't imitate it: Ranked Battles, Mystery Gift codes and other features
that talk to Nintendo's servers stay offline.

## For players

Playing the game never needs an account: offline (and nearby / with Steam friends) it uses the save on your PC as
always. Playing **on a server** does: an account on that server.

1. Launcher > **Options > Online**: type the server's address, e.g. `play.example.org` or `203.0.113.5:39200`, and tick
   **Online play** (the Steam relay plugin - the same tick box as on the Mods page).
2. Under **Account**, type a name and password and press **Create account** (an account **on that server only**), or
   **Sign in** to one you made before. You stay signed in (a token in `online/accounts.txt`); **Sign out** ends it.
3. Start the game, go to the trade (Arceus: Simona in the Galaxy Hall, Link Trade, nearby; Z-A: Link Play, Link Trade
   or Private Battle, nearby) and enter a Link Code. Your friend does the same with the same code. On a **world**
   server the other players are in the field with you (the server's owner picks; the Online tab shows which kind it
   is). Teams (Esc / Back+Start in the game > Team): see the guide.

Not signed in, the server lets you in no further: the game says "Sign in to <server> to play online there" (and at a
Link Code) - everything else plays as usual. Pick a code nobody else would use: anyone on that server who types the
same code lands in the same lobby, just like codes on the Switch.

### Your save and the account

Signing in links the save on your PC to the account (**Keep my save synced with this account**, on by default):

- the first sign-in with nothing on the server sends your save up; if the server already has one (you played on
  another PC), the newer one is used and the other is kept as a backup (`save/sync-backups/`) - the Online tab says
  which;
- while you play, the save on your PC is the one that counts (like Steam Cloud): it's synced when the game starts (if
  the server can be reached), a moment after each save, and when you quit;
- offline in between is fine - no errors; what couldn't go up goes up once the server answers again (tried every
  30 s while the game runs, and at the next start);
- if both changed (you played on two machines without syncing in between), nothing is overwritten: the newer one is
  used and the other is kept as a backup (`save/sync-backups/`, and the server keeps its last 10 versions too).
  **Sync now** and the last sync's result are on the Online tab.

The password is sent encrypted (TLS) and is never stored on your PC - only a sign-in token
(`online/accounts.txt`). The first time you sign in to a server, the game remembers that server's key; if the key
ever changes, the game refuses to talk to it ("the server's identity changed") until you press **Forget the
server's key** - only do that if the server's owner says they changed it. The game's log never holds your password,
token or the server's address.

## Running a server

**The guide for server owners is [docs/server-guide.md](../../docs/server-guide.md)**: download, run, forward the one
port (UDP + TCP), share the address; the two modes (`link` / `world`), accounts, teams; console commands; AMP, Docker,
systemd; security and troubleshooting.

In short: start `lzaserver` (one file per OS from https://github.com/MrWifi1143/LZA-Server/releases; or build it:
`sh contrib/lzaserver/build.sh`, `make lzaserver`, release archives `sh contrib/lzaserver/build-dist.sh`). Its first start writes `lzaserver.ini` (every setting, explained) and its TLS certificate, and prints the
address and port to forward. Flags with the same names override the ini (`--mode world --port 39300`).

The server has its own repository for its releases (MrWifi1143/LZA-Server): it is developed here and laid out there
by `sh contrib/lzaserver/split-repo.sh <its checkout>` (sources at its top with `acct_proto.h` from runtime/, the
vendored `third_party/`, the guide in `docs/`); the build scripts and the fuzzers work in both layouts.

Files here: `build.sh`, `split-repo.sh`, `Dockerfile` (in the server's own repository), `lzaserver.service` (systemd), `amp/` (CubeCoders AMP Generic-module template),
`build-dist.sh` (static Linux x86-64 / ARM64 and Windows builds with zig), `fuzz/` (libFuzzer harnesses for the UDP
packets and the accounts requests: `sh contrib/lzaserver/fuzz/run.sh [seconds] [jobs]`).

## Protocol

See the comment at the top of `lzaserver.c` (UDP; hello / lobby / hosting / data packets; a client may only speak with
the id it said hello with; data only reaches members of the same game's lobby). The game side is the relay plugin,
`contrib/steamrelay/steamrelay.c` (its "online server" mode). Accounts and save sync: `runtime/acct_proto.h` (TCP +
TLS), server `lzaserver_accounts.c`, game `runtime/acct.c` (in the runtime itself, so the PS5 port has it too).
