# Running a Legends recomp server (lzaserver)

PL:A Recomp and PL:Z-A Recomp have **no official online server**. Online play goes through servers that players
run themselves: anyone can host one for friends, a Discord community or everyone. This guide covers downloading
one, running it, opening it to the internet and keeping it up. The game itself never needs a server or an account:
offline play, nearby play on one network and Steam friends work without one.

One server serves **both games** (Arceus players meet Arceus players, Z-A players meet Z-A players).

## What players get

| | **link** server | **world** server |
|---|---|---|
| Link Trades by Link Code | yes | yes |
| Private Battles by passcode (Z-A) | yes | yes |
| Teams of up to 4 (see below) | yes | yes |
| Everyone sees everyone in the field | - | yes |
| Time of day shared, set by the server | - | yes |
| Accounts + save sync | yes (if on) | yes (if on) |

**You choose the mode** in `lzaserver.ini` (`mode = link` or `mode = world`). Players don't choose anything: their
game sees what kind of server it is (the launcher's Online tab shows it) and follows it.

Not available on any server: Ranked Battles, Mystery Gift codes, news. Those talk to Nintendo's servers, and these
servers don't imitate them.

## 1. Download and run

Download the archive for your server's operating system from the server's release page,
**https://github.com/MrWifi1143/LZA-Server/releases** (`<ver>` = the server's version, e.g. 2.0):

| OS | File | Run |
|---|---|---|
| Linux (x86-64) | `lzaserver-<ver>-linux-x86_64.tar.gz` | `./lzaserver` |
| Linux (ARM64: Raspberry Pi 4/5, ARM VPS) | `lzaserver-<ver>-linux-arm64.tar.gz` | `./lzaserver` |
| Windows | `lzaserver-<ver>-windows-x86_64.zip` | `lzaserver.exe` |

Each one is a single file with nothing to install. Put it in a folder of its own and start it. On Windows you can
double-click it, but a terminal is better because the window stays open if something goes wrong.

On its first start it:

- writes **`lzaserver.ini`** next to it, with every setting, its safe default and an explanation;
- makes its own **TLS certificate** in `lzaserver-data/tls/` (for accounts) and prints the certificate's fingerprint;
- prints **this PC's address and the one port to forward**, then `lzaserver ready on port 39200`.

```
lzaserver: first start - wrote lzaserver.ini with the default settings (edit it and restart to change them)
lzaserver 2.0: "A Legends recomp server" - LINK server: Link Trades and Private Battles by Link Code
...
lzaserver: players from other homes: forward port 39200 (UDP AND TCP) on your router to this PC (192.168.1.20), then share
  <your public IP address or domain>:39200  (players on this network: 192.168.1.20:39200)
lzaserver ready on port 39200 - type help for commands
```

Players on your own network can join right away with the LAN address it prints.

## 2. Open it to the internet

1. **Forward the port** on your router to the PC running the server: port **39200**, **both UDP and TCP**, to the LAN
   address the server printed. UDP carries play; TCP carries accounts and save sync. Router menus call this "Port
   Forwarding", "Virtual Server" or "NAT". Give the PC a fixed LAN address (a "DHCP reservation") so the forward
   keeps working.
2. **Firewall:** Windows asks the first time the server runs; allow it, including "Public" networks if players come
   from the internet. On Linux with a firewall: `sudo ufw allow 39200` (both protocols), or
   `sudo firewall-cmd --add-port=39200/udp --add-port=39200/tcp --permanent && sudo firewall-cmd --reload`.
3. **Your address:** search "what is my IP" from the server's network. Home addresses can change, so a free
   dynamic-DNS name (DuckDNS, No-IP, your router's built-in one) is easier to share. The game looks the name up
   again by itself when the address changes.
4. **Share it:** players type `your.address:39200` in the launcher (Options > Online).

If players can't connect, check from outside your network (a phone on mobile data with the game isn't needed: ask
a friend). The usual causes are: the forward points at the wrong LAN address, only UDP or only TCP is forwarded, or
your provider uses **CGNAT** (your router's WAN address differs from "what is my IP"). With CGNAT, forwards can't
work: rent a small VPS (any 1 vCPU / 512 MB Linux VPS is plenty), or use a tunnel that carries UDP.

IPv6 works as well: the server listens on IPv4 and IPv6 at once, and players can give `[2001:db8::5]:39200`.

## 3. For players

1. Launcher > **Options > Online**: type the server's address and tick **Online play**. The Online tab shows the
   server's name, its kind (link or world), how many players are on, and whether it needs an account.
2. **Create account** with a name and password. The account lives on that server only. **Sign in** if you made one
   before. Signing in links your save to the account: it is synced while you play and kept on the server, so you can
   continue on another PC.
3. In the game:
   - **Link Trade:** Z-A: Link Play > Link Trade. Arceus: Simona in the Galaxy Hall. Both players enter the same
     Link Code.
   - **Private Battle (Z-A):** one player creates a room, the other joins with its passcode.
   - **World server:** other players appear in the field. Walk up to one to trade.
   - **Teams:** press Esc (keyboard) or Back + Start (controller) in the game, choose **Team**, then **Make a team**
     or **Join a team** with a teammate's 6-letter code. In a team:
     - Link Code and passcode boxes are filled in for you, so teammates meet without typing codes.
     - The leader's current mission is shared. Teammates see its objective and marker tagged **Sharing**, can help,
       and get rewards when it is done.
     - A teammate's own mission moves on too, but only when they are on the **same mission at the same step**, and
       only for action steps (catch, defeat, collect, reach). Talks and cutscenes stay each player's own.
     - Story progress is never copied between saves. To work on someone else's mission, make them the leader
       (Team > Make leader).

## 4. Settings (`lzaserver.ini`)

Edit `lzaserver.ini` and restart the server. Command-line flags with the same names override the file, for
example `./lzaserver --mode world --name "Friday Trades" --port 39300`.

| Setting | Default | What it does |
|---|---|---|
| `name` | A Legends recomp server | shown in players' Online tab |
| `mode` | `link` | `link`: trades / battles by code. `world`: also the shared world and shared time |
| `port` | 39200 | the one port, UDP + TCP |
| `bind` | (all) | listen on one address only, e.g. `192.168.1.20` or `::1` |
| `max_players` | 64 | players at once |
| `accounts` | `required` | `required`: only signed-in players play (and get save sync). `open`: accounts optional (save sync), anyone plays. `none`: no accounts, anyone plays (a LAN party, friends you trust) |
| `signups` | `open` | `closed`: players can't make accounts from the game. You make them (console `adduser`) |
| `data` | `lzaserver-data` | accounts, saves, certificate. **Back this folder up** |
| `cert`, `key` | (own) | your own TLS certificate and key (PEM), e.g. Let's Encrypt for your domain |
| `save_max_mb` | 32 | largest save taken (a Z-A save is about 6 MB) |
| `save_versions` | 10 | versions of each save kept per account |
| `quota_mb` | 256 | per account, all versions of all games together |
| `max_accounts` | 1000 | |
| `world_time` | `cycle` | world mode: `cycle` = days pass at the games' own pace (one game day = 72 minutes), the same for everyone. `HH:MM` = always that time (e.g. `21:00`). A player's story can still hold its own time in some scenes |
| `world_crowd`, `world_near` | 16, 120 | big world servers: with more players than `world_crowd` in one game's world, players farther than `world_near` metres get each other's positions only every 2 s, which cuts traffic a lot |
| `teams` | `on` | teams of up to 4 |

Older flags still work: `--max-clients`, `--open-play` (= `accounts = open`), `--no-accounts` (= `accounts = none`),
`--signup`, `--world-crowd`, `--world-near`.

## 5. Console commands

Type these in the server's window, AMP's console or `docker attach`:

| Command | |
|---|---|
| `help` | the list |
| `players` | who is on, in which game, in the world / a lobby / a team |
| `adduser NAME [PASSWORD]` | make an account. Without a password, a random one is made and printed, so you can give it to the player |
| `resetpw NAME [PASSWORD]` | new password for a player who forgot theirs; they are signed out everywhere |
| `signups open` / `signups closed` | allow or stop new accounts from the game (until a restart: set `signups` in the ini to keep it) |
| `mode link` / `mode world` | switch the mode now (until a restart: set it in the ini). Players' games follow within seconds; a game started on a link server shows the shared world after its next start |
| `stop` | stop the server (Ctrl-C does too) |

Passwords typed in the console show in its log (and AMP's). `adduser NAME` without one avoids typing it, though the
random password it makes is printed. While the server is stopped, `lzaserver --add-user NAME` reads the password
from the keyboard instead.

The log prints `[join] <id> (<name>) <game>` and `[leave] ...` when players come and go, `[status] N players online`
every minute, and how much traffic it passed on. It doesn't log passwords, tokens or what players trade.

## 6. Hosting options

### AMP (CubeCoders)

The repository has an AMP Generic-module template in `contrib/lzaserver/amp/` (`lzaserver.kvp`,
`lzaserverconfig.json`, `lzaservermetaconfig.json`, `lzaserverports.json`, `lzaserverupdates.json`). It gives you:

- download and update from the server's GitHub releases (MrWifi1143/LZA-Server: the newest release's
  `lzaserver-*-windows-x86_64.zip` / `-linux-x86_64.tar.gz` / `-linux-arm64.tar.gz`). AMP downloads without a login,
  so this only works while that repository's releases are public;
- every setting in AMP's panel, written into `lzaserver.ini`;
- the port managed by AMP (UDP + TCP);
- start and stop (AMP sends `stop`);
- AMP's player list, from the `[join]` and `[leave]` lines;
- a "Players Online" metric;
- the console commands above in AMP's console.

To use it before it is in CubeCoders' template list: in ADS, Configuration > Instance Deployment > Configuration
Repositories, add a GitHub repository holding these five files (your own fork is fine) as `user/repo:branch`, press
Fetch, then create an instance of "Legends Recomp Server". To keep it local only: put the five files in
`Plugins/ADSModule/DeploymentTemplates/LOCAL-lzaserver-main/` and add `LOCAL/lzaserver:main`.

After creating the instance, press **Update** once to download the server, then **Start**. Forward the port AMP
shows (UDP + TCP) as in step 2.

### Docker

```sh
docker build -t lzaserver .        # in the server's source (MrWifi1143/LZA-Server)
docker run -dit --name lzaserver --restart unless-stopped \
    -p 39200:39200/udp -p 39200:39200/tcp -v lzaserver-data:/data lzaserver
```

- **Settings:** `/data/lzaserver.ini` lives in the volume. Change it and run `docker restart lzaserver`, or add flags
  after the image name (`... lzaserver --mode world`).
- **Console:** `docker attach lzaserver`, then detach with **Ctrl-P Ctrl-Q**. Ctrl-C stops the server.
- **Log:** `docker logs -f lzaserver`.

### systemd (Linux)

```sh
sudo install -m 755 lzaserver /usr/local/bin/lzaserver
sudo cp contrib/lzaserver/lzaserver.service /etc/systemd/system/
sudo systemctl daemon-reload && sudo systemctl enable --now lzaserver
journalctl -u lzaserver -f
```

- **Settings and data:** `/var/lib/lzaserver/`. The service runs as a throwaway user and is sandboxed.
- **Console:** a service has none. To make an account while it runs:
  `sudo lzaserver --data /var/lib/lzaserver/lzaserver-data --add-user NAME`
  (accounts are files, so no restart is needed; afterwards
  `sudo chown -R --reference=/var/lib/lzaserver /var/lib/lzaserver/lzaserver-data`).

### Windows: keep it running

Leave the window open. To start it with Windows, put a shortcut to `lzaserver.exe` in
`shell:startup`, or make a scheduled task "At log on" with "Start in" set to its folder.

### Building it yourself

`sh build.sh` (any Linux / macOS with a C compiler) makes `build/lzaserver`; `ZIG=/path/to/zig sh build-dist.sh` makes
the three release archives from one PC. The fuzzers: `sh fuzz/run.sh [seconds] [jobs]` (clang).

The server is developed inside the recomps' repository (`contrib/lzaserver/`, sharing `runtime/acct_proto.h` and the
vendored Mbed TLS / Monocypher with the game) and copied out to its own repository for releases:
`sh contrib/lzaserver/split-repo.sh <checkout of LZA-Server>` lays it out there (sources at the top, `acct_proto.h`
beside them, `third_party/`, `amp/`, `fuzz/`, this guide in `docs/`). `build.sh`, `build-dist.sh`, `fuzz/run.sh`
work in both layouts; the Dockerfile builds in the server's own repository.

## 7. Security and privacy

**Accounts and passwords**
- Accounts use TLS 1.3. The game remembers your server's key the first time a player signs in, so keep
  `lzaserver-data/tls/key.pem` private and backed up. A new key makes every player's game refuse the server until
  they press "Forget the server's key".
- With your own domain, `cert` / `key` from Let's Encrypt avoid that. Renew with the same key (certbot
  `--reuse-key`).
- Passwords are stored only as salted Argon2id hashes. Sessions are stored as hashes of random tokens.
- Sign-in tries are limited: 5 wrong per account and 8 per address in 10 minutes, and 3 new accounts per address
  per hour.

**Attacks the server resists**
- Forged addresses get nothing amplified: every client proves its address with a cookie first.
- Packets claiming another player's id are dropped.
- Each player may send at most 3000 packets a second.

**What the server keeps**
- It keeps accounts and saves.
- For play, it remembers a player only while they are connected (15 s after their last packet).
- The log shows players' IP addresses (as any server's does). Treat it as private.

## 8. Troubleshooting

| Problem | Likely cause |
|---|---|
| `can't use UDP port 39200` | another program, or another lzaserver, has the port. Change `port` |
| Online tab: "No answer from the server" | server not running, wrong address, port not forwarded (UDP), firewall |
| "Can't reach the server ... TCP port open?" | TCP not forwarded or blocked: accounts need TCP |
| "the server's identity changed" | the server's `lzaserver-data/tls` was lost or replaced. The owner should restore it; players press "Forget the server's key" only if the owner says so |
| Friends on the same network as the server can't join with the public address | your router lacks "NAT loopback": they use the LAN address |
| A world server shows no one | both players must be signed in (accounts = required) and in the same game. Players appear within 55 m |
| `[status]` shows players, but trades don't start | both must enter the same Link Code. In a team, the code is filled in for you |
