lzaserver - an online server for PL:A Recomp and PL:Z-A Recomp (Legends: Arceus / Legends: Z-A recompilations)
==============================================================================================================

Community-run: there is no official server. Anyone can run this one for their friends or for everyone.

Quick start
  1. Put this file in a folder of its own and start it:
       Linux:   ./lzaserver          Windows: double-click lzaserver.exe (or run it in a terminal)
     The first start writes lzaserver.ini (every setting, explained) and the server's TLS certificate
     (lzaserver-data/), then prints this PC's address and the ONE port to forward.
  2. Forward that port (default 39200), UDP AND TCP, on your router to this PC. Allow it in the firewall
     (Windows asks the first time - allow "Private" and "Public" if players come from the internet).
  3. Tell players: <your public IP address or domain>:39200 - they type it in the launcher, Options > Online,
     tick Online play, and create an account there (an account on YOUR server only).

What it is for (lzaserver.ini, mode):
  link   Link Trades and Private Battles by Link Code (default)
  world  also a shared world: everyone on the server sees everyone in the field, and the time of day is the server's
Accounts (accounts): required (default) / open / none.  Teams of up to 4: teams = on (default).

Console commands while it runs (type them in its window / AMP's console):
  help, players, adduser NAME [PASSWORD], resetpw NAME [PASSWORD], signups open|closed, mode link|world, stop

Back up lzaserver-data (accounts, saves, the certificate key). Full guide, AMP / Docker / systemd:
docs/server-guide.md in the recomp's source (https://github.com/MrWifi1143/LZA-Recomp).
