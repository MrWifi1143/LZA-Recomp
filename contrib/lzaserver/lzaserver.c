// lzaserver: an online server for PL:A Recomp / PL:Z-A Recomp - community-run (there is no official one). Players put
// its address in the launcher (Options > Online). Guide for owners: docs/server-guide.md.
//
// The owner picks what the server is for (lzaserver.ini `mode`):
//   link   Link Trades / Private Battles by Link Code: players who enter the same Link Code (or Private Battle
//          passcode) in the same game meet in a lobby here, and the server passes their games' traffic between them
//          (the game's own "Nearby" play, carried over the internet).
//   world  the same, plus a shared world: everyone on the server sees everyone in the field, and the world's time of
//          day follows the server. Players' games follow the server's mode: nothing to tick on their side.
// Teams (both modes, up to 4 players, made / joined with a code): teammates trade and battle without typing codes, and
// the leader's missions are shared (runtime side: hle/team.c).
//
// Settings: lzaserver.ini (written with every setting explained at the first start; `--config FILE` for another one),
// then command-line flags (the same names: --mode world, --port 39200 ...) override it. Console commands (stdin - a
// terminal, AMP's console, `docker attach`): help, players, adduser, resetpw, signups, mode, stop.
//
// Accounts and save sync (lzaserver_accounts.c, protocol in runtime/acct_proto.h): TCP + TLS on the same port number.
// `accounts = required` (the default): playing here needs an account here - a client whose hello doesn't carry a valid
// play ticket is told 'A' 1 "sign in" and gets nothing passed on. `open`: accounts keep saves, anyone plays. `none`: no
// accounts at all (also: build with -DLZA_NO_ACCOUNTS, then this file alone is the server). Nobody needs an account to
// play the game itself, offline or nearby.
//
// Protocol (UDP, every packet starts with its type byte; ids are u64 little-endian, picked at random by each client):
//   client -> server  'H' ver(1) id game(1: Arceus, 2: Z-A)   hello / keep-alive, every 2 s
//                     'L' id code[8]                          join the lobby of that Link Code (8 ASCII digits), of a
//                                                             Private Battle room ('B' + 7 digits: B000 + passcode), or
//                                                             of the player's team ('T' + its 6-letter code + '#')
//                     'P' id hosting(1)                       the client's game hosts a network / no longer
//                     'D' id to payload                       pass payload to another client of the same lobby
//                     'W' id on(1)                            in the shared world or not (world servers only)
//                     'X' id payload (up to 96 bytes)         to everyone in the shared world of the same game
//                     'T' id op(1) ...                        teams: 'C' make one; 'J' code[6] join one; 'Q' leave;
//                                                             'L' id lead (the leader hands over); 'D' payload (up to
//                                                             200 bytes) to the teammates
//                     'Q' ver(1) zero padding to 64 bytes     what is this server? (no client made: the launcher's
//                                                             Online tab; the answer is never bigger than the question)
//   server -> client  'C' cookie[8]                           the answer to every hello: this address's cookie
//                     'A' status(1)                           (accounts required) 0 in, 1 sign in to play here, 2
//                                                             ticket unknown - the answer to a hello with the cookie
//                     'I' ver(1) mode(1) flags(1) 0(1) players(2) max(2) time(4) name_len(1) name[<=40]
//                                                             the server: mode 0 link / 1 world; flags 1 accounts
//                                                             required, 2 accounts (save sync) here, 4 sign-ups open,
//                                                             8 teams; time: the world's time of day in game seconds
//                                                             (0..86399; 0xffffffff none - a link server) - after each
//                                                             hello with the cookie, and to a 'Q'
//                     'M' n (id hosting(1)) x n code[8]       the lobby's other members, every second (and at once
//                                                             when someone comes in or starts / stops hosting)
//                     'D' from payload                        a lobby member's payload
//                     'X' from payload                        a shared-world player's payload
//                     'T' 'R' code[6] n (id lead(1) nlen(1) name) x n   the team (n 0: in none), on a change + every 5 s
//                     'T' 'D' from payload                    a teammate's payload
//                     'T' 'E' why(1)                          1 no such team, 2 full, 3 teams off, 4 another game's
//   client -> server  'H' ver(1) id game(1) cookie[8]         a hello with the cookie last heard (19 bytes)
//                     ... ticket[8] mac[8]                    signed in: a play ticket + MAC (35 bytes, acct_proto.h)
// A packet whose id isn't the one that address said hello with is dropped (no speaking for others).
// An id's hello from a new address is taken once the old address has been quiet 5 s (a home router's new port) - with
// that address's cookie if the id's old address had one.
//
// Return routability (2026-11-17): a UDP sender's address can be forged, so a hello "from" someone else's address would
// have the server stream lobby lists and shared-world traffic at them - a reflection / amplification attack. Every
// hello is answered with a cookie (9 bytes: never more than the hello's 11): a keyed hash (SipHash-2-4, a secret made at
// start) of the address, the id and the minute. Only whoever really receives at that address can echo it: a client
// whose hello carries its address's cookie (this minute's or the last one's) is VERIFIED and gets everything. Until then
// the server sends an address at most as many bytes as it has received from it (a byte budget, capped at 64 KB).
// Older clients (no cookie echoed) keep working within that budget. Older servers ignore a new client's extra bytes,
// 'Q' and 'T'; older clients ignore 'I' and 'T'.
#ifdef _WIN32
#define _CRT_RAND_S  // (rand_s: the cookie key)
#endif
#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#ifndef LZA_NO_ACCOUNTS
#include "acct_proto.h"
#include "lzaserver_accounts.h"
#endif
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define NO_SOCK INVALID_SOCKET
static uint64_t now_ms(void) { return GetTickCount64(); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define NO_SOCK (-1)
static uint64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}
#endif

#define VERSION 1
#define SERVER_VERSION "2.0"  // (lzaserver itself: printed at start; the protocol stays VERSION 1)
#define IDLE_MS 15000
#define REBIND_MS 5000  // (an id whose address has been quiet this long may come back from another address)
#define MAX_PER_SEC 3000  // (packets a client may send per second; more are dropped)
#define BUDGET_MAX 65536  // (bytes an unverified address may have in hand: what it sent, not yet answered)
#define OLD_CLIENT_MS 10000  // (no cookie echoed this long after its first hello: logged once as an older client)
#define QUERY_LEN 64      // ('Q': padded to this, and 'I' is never longer)
#define TEAM_MAX 4
#define TEAM_DATA_MAX 200
#define TEAM_LIST_MS 5000
// Interest management (2026-11-17): with more than world_crowd players (default 16) in one game's world, a player's
// position packets (~20 a second) go at full rate only to players within world_near metres (default 120) of them;
// players farther away get one every 2 s. Everything else goes to everyone. A player whose position isn't known (none
// sent in 10 s: in a menu, a loading screen) gets everything.
#define WORLD_FAR_MS 2000
#define WORLD_POS_MS 10000

// ---- settings (lzaserver.ini, then flags)
typedef struct {
    char name[48];
    int mode;      // 0 link, 1 world
    int port;
    char bind[64];
    int max_players;
    int accounts;  // 0 none, 1 open (accounts keep saves, anyone plays), 2 required
    bool signup;
    char data[512], cert[512], key[512];
    int save_max_mb, save_versions, quota_mb, max_accounts;
    char world_time[16];  // "cycle" (the games' own day, kept by the server) or "HH:MM" (always that time)
    int world_crowd;
    float world_near;
    bool teams;
} Config;
static Config g_cfg = {"A Legends recomp server", 0, 39200, "", 64, 2, true, "lzaserver-data", "", "", 32, 10, 256, 1000,
                       "cycle", 16, 120.0f, true};

// The first start's lzaserver.ini: every setting, its default and what it does (also read by AMP's panel: [server])
static const char k_ini[] =
    "# lzaserver.ini - your Legends recomp online server's settings (PL:A Recomp and PL:Z-A Recomp).\n"
    "# Written at the first start with safe defaults; edit and restart the server. Command-line flags with the same\n"
    "# names (--mode world, --port 39300, ...) override what is here. Guide: docs/server-guide.md in the recomp's repo.\n"
    "[server]\n"
    "# The name players see in the launcher's Online tab.\n"
    "name = A Legends recomp server\n"
    "\n"
    "# What the server is for:\n"
    "#   link  - Link Trades and Private Battles by Link Code only (players meet by typing the same code)\n"
    "#   world - also a shared world: everyone on the server sees everyone in the field, and the world's time of day\n"
    "#           follows the server. Players don't tick anything: their game follows the server's mode.\n"
    "mode = link\n"
    "\n"
    "# One port number for both UDP (play) and TCP (accounts, save sync). Forward it on your router - UDP AND TCP.\n"
    "port = 39200\n"
    "# The address to listen on; empty = every address of this PC (IPv4 and IPv6).\n"
    "bind =\n"
    "# Players on the server at once.\n"
    "max_players = 64\n"
    "\n"
    "# Accounts (made in the game: Options > Online > Create account - an account on THIS server only):\n"
    "#   required - only signed-in players play here (they also get their save synced) - recommended\n"
    "#   open     - accounts keep saves, but anyone may play without signing in\n"
    "#   none     - no accounts and no save sync: anyone plays (a LAN party, friends you trust)\n"
    "accounts = required\n"
    "# open: players make accounts from the game. closed: only you, with the console command  adduser NAME\n"
    "signups = open\n"
    "# Where accounts, saves and the server's TLS certificate live - back this folder up.\n"
    "data = lzaserver-data\n"
    "# Your own TLS certificate + key (PEM, e.g. Let's Encrypt for your domain). Empty: the server makes its own at the\n"
    "# first start (players' games remember its key the first time they sign in).\n"
    "cert =\n"
    "key =\n"
    "# Save sync limits: largest save (a Z-A save is about 6 MB), versions kept per game, space per account, accounts.\n"
    "save_max_mb = 32\n"
    "save_versions = 10\n"
    "quota_mb = 256\n"
    "max_accounts = 1000\n"
    "\n"
    "# world mode: the time of day everyone shares. cycle = days pass as they do in the games (the server keeps the\n"
    "# clock); HH:MM (24 h, e.g. 12:00 or 21:30) = always that time. (Players' stories can still hold their own time\n"
    "# in some scenes.)\n"
    "world_time = cycle\n"
    "# world mode, big servers: with more players than world_crowd in one game's world, far players' positions are\n"
    "# sent less often (players nearer than world_near metres: always at full rate).\n"
    "world_crowd = 16\n"
    "world_near = 120\n"
    "\n"
    "# Teams of up to 4 (made / joined in the game with a code): teammates trade and battle without typing codes, and\n"
    "# the leader's missions are shared. on / off\n"
    "teams = on\n";

static void trim(char *s) {
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    size_t k = 0;
    while (s[k] && isspace((unsigned char)s[k])) k++;
    if (k) memmove(s, s + k, strlen(s + k) + 1);
}
static bool yes(const char *v) { return !strcmp(v, "on") || !strcmp(v, "1") || !strcmp(v, "yes") || !strcmp(v, "true") || !strcmp(v, "open"); }
// One setting by name ("port", or a flag "--port" without its dashes); false: unknown key or a bad value (err says)
static bool set_key(const char *k, const char *v, char *err, size_t en) {
    Config *c = &g_cfg;
    if (!strcmp(k, "name")) snprintf(c->name, sizeof c->name, "%s", v);
    else if (!strcmp(k, "mode")) {
        if (!strcmp(v, "link")) c->mode = 0;
        else if (!strcmp(v, "world")) c->mode = 1;
        else return snprintf(err, en, "mode is link or world, not \"%s\"", v), false;
    } else if (!strcmp(k, "port")) {
        c->port = atoi(v);
        if (c->port < 1 || c->port > 65535) return snprintf(err, en, "port is 1-65535"), false;
    } else if (!strcmp(k, "bind")) snprintf(c->bind, sizeof c->bind, "%s", v);
    else if (!strcmp(k, "max_players") || !strcmp(k, "max-clients") || !strcmp(k, "max_clients")) c->max_players = atoi(v);
    else if (!strcmp(k, "accounts")) {
        if (!strcmp(v, "required")) c->accounts = 2;
        else if (!strcmp(v, "open")) c->accounts = 1;
        else if (!strcmp(v, "none")) c->accounts = 0;
        else return snprintf(err, en, "accounts is required, open or none"), false;
    } else if (!strcmp(k, "signups") || !strcmp(k, "signup")) c->signup = yes(v);
    else if (!strcmp(k, "data")) snprintf(c->data, sizeof c->data, "%s", v);
    else if (!strcmp(k, "cert")) snprintf(c->cert, sizeof c->cert, "%s", v);
    else if (!strcmp(k, "key")) snprintf(c->key, sizeof c->key, "%s", v);
    else if (!strcmp(k, "save_max_mb") || !strcmp(k, "save-max-mb")) c->save_max_mb = atoi(v);
    else if (!strcmp(k, "save_versions") || !strcmp(k, "save-versions")) c->save_versions = atoi(v);
    else if (!strcmp(k, "quota_mb") || !strcmp(k, "quota-mb")) c->quota_mb = atoi(v);
    else if (!strcmp(k, "max_accounts") || !strcmp(k, "max-accounts")) c->max_accounts = atoi(v);
    else if (!strcmp(k, "world_time") || !strcmp(k, "world-time")) {
        int h, m;
        if (strcmp(v, "cycle") && !(sscanf(v, "%d:%d", &h, &m) == 2 && h >= 0 && h < 24 && m >= 0 && m < 60))
            return snprintf(err, en, "world_time is cycle or HH:MM"), false;
        snprintf(c->world_time, sizeof c->world_time, "%s", v);
    } else if (!strcmp(k, "world_crowd") || !strcmp(k, "world-crowd")) c->world_crowd = atoi(v);
    else if (!strcmp(k, "world_near") || !strcmp(k, "world-near")) c->world_near = (float)atof(v);
    else if (!strcmp(k, "teams")) c->teams = yes(v);
    else return snprintf(err, en, "unknown setting \"%s\"", k), false;
    return true;
}
// lzaserver.ini (or --config): read it; missing -> written with the defaults (the first start). 0 ok, 1 its errors
static int load_ini(const char *path, bool *made, bool may_write) {
    FILE *f = fopen(path, "r");
    if (!f && !may_write) return 0;
    if (!f) {
        f = fopen(path, "w");
        if (f) {
            fputs(k_ini, f);
            fclose(f);
            *made = true;
        } else fprintf(stderr, "lzaserver: can't write %s (%s) - running with the defaults\n", path, strerror(errno));
        return 0;
    }
    char line[1024], err[160];
    int ln = 0, bad = 0;
    while (fgets(line, sizeof line, f)) {
        ln++;
        trim(line);
        if (!line[0] || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        char *eq = strchr(line, '=');
        if (!eq) { fprintf(stderr, "lzaserver: %s line %d: no '=' (key = value)\n", path, ln), bad++; continue; }
        *eq = 0;
        char *k = line, *v = eq + 1;
        trim(k), trim(v);
        size_t vn = strlen(v);
        if (vn >= 2 && v[0] == '"' && v[vn - 1] == '"') v[vn - 1] = 0, v++;
        if (!set_key(k, v, err, sizeof err)) fprintf(stderr, "lzaserver: %s line %d: %s\n", path, ln, err), bad++;
    }
    fclose(f);
    return bad ? 1 : 0;
}

// IPv6 (2026-11-18): the server listens on both (one dual-stack socket, :: - or IPv4 alone where the PC has no IPv6, or
// the bind address's own family). Every client address is kept as IPv6, an IPv4 one as ::ffff:a.b.c.d.
typedef struct sockaddr_in6 Addr;
typedef struct {
    bool used;
    uint64_t id;
    Addr addr;
    uint8_t game, hosting;
    bool world;    // (in the shared world: 'W')
    char code[9];  // ("" not in a lobby)
    uint64_t seen, window, since;
    uint32_t count;
    bool verified, old_logged;  // (its hello echoed its address's cookie: see above)
    uint32_t budget;            // (unverified: bytes it may still be sent - what it sent, less what it was sent)
    uint64_t trimmed;           // (bytes not sent to it for want of budget, for the log)
    bool in;                    // (signed in: its hello carried a play ticket's MAC - or the server needs no account)
    bool joined;                // ("[join]" printed: playing here - AMP's player list)
    uint8_t auth_said;          // (the last 'A' status sent, + 1: logged on change)
    char user[32];              // (the ticket's account)
    float pos[3];               // (shared world: where its player was, from its last position packet - interest management)
    uint64_t pos_at, far_next;  // (when that came; when its next position packet may go to players far from it)
    int team;                   // (index into g_team, -1 none)
    uint64_t team_sent;         // (its last team list)
} Client;

typedef struct {
    bool used;
    char code[7];
    uint8_t game;
    int n;
    uint64_t member[TEAM_MAX];  // (ids; member[0] leads)
} Team;

static Client *g_c;
static Team *g_team;
static int g_max = 64;
static sock_t g_s;
static int g_fam = AF_INET6;  // (the socket's: AF_INET where IPv6 isn't there or bind is an IPv4 address)
static volatile int g_stop;
static void addr_in(Addr *o, const struct sockaddr_storage *a) {  // (from recvfrom: as IPv6)
    memset(o, 0, sizeof *o);
    o->sin6_family = AF_INET6;
    if (a->ss_family == AF_INET) {
        const struct sockaddr_in *v4 = (const struct sockaddr_in *)a;
        o->sin6_addr.s6_addr[10] = o->sin6_addr.s6_addr[11] = 0xff;
        memcpy(o->sin6_addr.s6_addr + 12, &v4->sin_addr, 4), o->sin6_port = v4->sin_port;
    } else {
        const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)a;
        o->sin6_addr = v6->sin6_addr, o->sin6_port = v6->sin6_port, o->sin6_scope_id = v6->sin6_scope_id;
    }
}
static bool addr_v4(const Addr *a) {  // (an IPv4 address, ::ffff:a.b.c.d)
    static const uint8_t pre[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    return !memcmp(a->sin6_addr.s6_addr, pre, 12);
}
static socklen_t addr_out(const Addr *a, struct sockaddr_storage *o) {  // (for sendto, in the socket's family)
    memset(o, 0, sizeof *o);
    if (g_fam == AF_INET) {
        struct sockaddr_in *v4 = (struct sockaddr_in *)o;
        v4->sin_family = AF_INET, v4->sin_port = a->sin6_port;
        memcpy(&v4->sin_addr, a->sin6_addr.s6_addr + 12, 4);
        return sizeof *v4;
    }
    memcpy(o, a, sizeof *a);
    return sizeof *a;
}
static void send_raw(const Addr *a, const void *p, size_t n) {
    struct sockaddr_storage o;
    socklen_t ol = addr_out(a, &o);
    sendto(g_s, (const char *)p, (int)n, 0, (const struct sockaddr *)&o, ol);
}
static void sock_close(sock_t s) {
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}
// A listening socket on port (UDP or TCP): bind "" = every address, IPv6 and IPv4 (IPv4 only where IPv6 is off);
// an IPv4 / IPv6 address ("::1", "[::1]") = that one. *fam: the socket's family. (lzaserver_accounts.c: its TCP one)
sock_t lza_listen(int type, const char *bind_addr, int port, int *fam) {
    char b[80];
    snprintf(b, sizeof b, "%s", bind_addr ? bind_addr : "");
    if (b[0] == '[' && strchr(b, ']')) memmove(b, b + 1, strlen(b)), *strchr(b, ']') = 0;
    struct sockaddr_in6 a6 = {0};
    struct sockaddr_in a4 = {0};
    a6.sin6_family = AF_INET6, a6.sin6_port = htons((uint16_t)port), a6.sin6_addr = in6addr_any;
    a4.sin_family = AF_INET, a4.sin_port = htons((uint16_t)port), a4.sin_addr.s_addr = htonl(INADDR_ANY);
    bool v4 = b[0] && inet_pton(AF_INET, b, &a4.sin_addr) == 1, v6 = !v4 && b[0] && inet_pton(AF_INET6, b, &a6.sin6_addr) == 1;
    if (b[0] && !v4 && !v6) return NO_SOCK;
    sock_t s = NO_SOCK;
    if (!v4) {  // (IPv6 - both families on one socket unless a single IPv6 address was given)
        s = socket(AF_INET6, type, 0);
        if (s != NO_SOCK) {
            int off = 0, on = 1;
            setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&off, sizeof off);
            if (type == SOCK_STREAM) setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof on);
            if (bind(s, (struct sockaddr *)&a6, sizeof a6)) sock_close(s), s = NO_SOCK;
            else *fam = AF_INET6;
        }
        if (s != NO_SOCK || v6) return s;
    }
    s = socket(AF_INET, type, 0);
    if (s == NO_SOCK) return s;
    int on = 1;
    if (type == SOCK_STREAM) setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof on);
    if (bind(s, (struct sockaddr *)&a4, sizeof a4)) {
        sock_close(s);
        return NO_SOCK;
    }
    *fam = AF_INET;
    return s;
}
static uint64_t g_fwd_packets, g_fwd_bytes, g_world_packets, g_trimmed, g_world_held, g_team_packets;
static int g_world_n[4];  // (players in each game's shared world, counted every second)
static bool world_far(const Client *a, const Client *b, uint64_t now) {  // (both placed lately, and farther apart than near)
    if (!a->pos_at || !b->pos_at || now - a->pos_at > WORLD_POS_MS || now - b->pos_at > WORLD_POS_MS) return false;
    float dx = a->pos[0] - b->pos[0], dy = a->pos[1] - b->pos[1], dz = a->pos[2] - b->pos[2];
    return dx * dx + dy * dy + dz * dz > g_cfg.world_near * g_cfg.world_near;
}
// Accounts required to play here (accounts = required; open / none: anyone) - acct_proto.h
static bool g_need_auth, g_have_accounts;
#define PLAYS(c) (!g_need_auth || (c)->in)

// ---- cookies: SipHash-2-4 (keyed hash) of {address, port, id, minute} with a secret made at start
static uint64_t g_key[2];
#define ROTL(x, b) (uint64_t)(((x) << (b)) | ((x) >> (64 - (b))))
#define SIPROUND do { v0 += v1; v1 = ROTL(v1, 13); v1 ^= v0; v0 = ROTL(v0, 32); v2 += v3; v3 = ROTL(v3, 16); v3 ^= v2; \
    v0 += v3; v3 = ROTL(v3, 21); v3 ^= v0; v2 += v1; v1 = ROTL(v1, 17); v1 ^= v2; v2 = ROTL(v2, 32); } while (0)
static uint64_t siphash(const uint8_t *m, size_t n) {
    uint64_t v0 = 0x736f6d6570736575ull ^ g_key[0], v1 = 0x646f72616e646f6dull ^ g_key[1];
    uint64_t v2 = 0x6c7967656e657261ull ^ g_key[0], v3 = 0x7465646279746573ull ^ g_key[1];
    uint64_t b = (uint64_t)n << 56, w;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        memcpy(&w, m + i, 8);
        v3 ^= w;
        SIPROUND;
        SIPROUND;
        v0 ^= w;
    }
    for (size_t k = 0; i + k < n; k++) b |= (uint64_t)m[i + k] << (8 * k);
    v3 ^= b;
    SIPROUND;
    SIPROUND;
    v0 ^= b, v2 ^= 0xff;
    for (int r = 0; r < 4; r++) SIPROUND;
    return v0 ^ v1 ^ v2 ^ v3;
}
static uint64_t cookie(const Addr *a, uint64_t id, uint64_t minute) {
    uint8_t m[34];
    memcpy(m, a->sin6_addr.s6_addr, 16), memcpy(m + 16, &a->sin6_port, 2), memcpy(m + 18, &id, 8), memcpy(m + 26, &minute, 8);
    return siphash(m, sizeof m);
}
static bool cookie_ok(const Addr *a, uint64_t id, const uint8_t *c, uint64_t now) {
    uint64_t v, minute = now / 60000;
    memcpy(&v, c, 8);
    return v == cookie(a, id, minute) || v == cookie(a, id, minute - 1);
}
static void random_bytes(void *p, size_t n) {
    bool ok = false;
#ifdef _WIN32
    unsigned int r;
    ok = true;
    for (size_t i = 0; i < n; i += 4) {
        if (rand_s(&r)) { ok = false; break; }
        memcpy((uint8_t *)p + i, &r, n - i < 4 ? n - i : 4);
    }
#else
    FILE *f = fopen("/dev/urandom", "rb");
    ok = f && fread(p, 1, n, f) == n;
    if (f) fclose(f);
#endif
    if (!ok) {  // (no system randomness: the clock and this process's addresses - weaker, said so)
        static uint64_t x;
        x ^= now_ms() ^ (uint64_t)(uintptr_t)&x ^ (uint64_t)time(NULL) << 20;
        for (size_t i = 0; i < n; i++) {
            x += 0x9E3779B97F4A7C15ull;
            uint64_t z = x;
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull, z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
            ((uint8_t *)p)[i] = (uint8_t)(z ^ (z >> 31));
        }
        static bool said;
        if (!said) said = true, fprintf(stderr, "lzaserver: no system random source - cookies keyed from the clock\n");
    }
}

static const char *who(const Client *c, char *b) {  // ("a.b.c.d:port", "[v6]:port")
    char h[64] = "?";
    if (addr_v4(&c->addr)) inet_ntop(AF_INET, c->addr.sin6_addr.s6_addr + 12, h, sizeof h);
    else inet_ntop(AF_INET6, &c->addr.sin6_addr, h, sizeof h);
    snprintf(b, 64, addr_v4(&c->addr) ? "%s:%u" : "[%s]:%u", h, ntohs(c->addr.sin6_port));
    return b;
}
static const char *game_name(uint8_t g) { return g == 1 ? "Arceus" : g == 2 ? "Z-A" : "?"; }
static const char *player_name(const Client *c, char *b) {  // (its account, or "player-<4 hex>" with no accounts)
    if (c->user[0]) snprintf(b, 32, "%s", c->user);
    else snprintf(b, 32, "player-%04x", (unsigned)(c->id & 0xffff));
    return b;
}
static bool same_addr(const Addr *a, const Addr *b) {
    return !memcmp(&a->sin6_addr, &b->sin6_addr, sizeof a->sin6_addr) && a->sin6_port == b->sin6_port;
}
static Client *by_addr(const Addr *a) {
    for (int i = 0; i < g_max; i++)
        if (g_c[i].used && same_addr(&g_c[i].addr, a)) return &g_c[i];
    return NULL;
}
static Client *by_id(uint64_t id) {
    for (int i = 0; i < g_max; i++)
        if (g_c[i].used && g_c[i].id == id) return &g_c[i];
    return NULL;
}
static void send_to(Client *c, const void *p, size_t n) {
    if (!c->verified) {  // (an address that hasn't shown it is really there: never more than it sent)
        if (c->budget < n) { c->trimmed += n, g_trimmed += n; return; }
        c->budget -= (uint32_t)n;
    }
    send_raw(&c->addr, p, n);
}
static void earn(Client *c, int n) {  // (an unverified address sent n bytes: that much may go back)
    if (!c->verified) c->budget = c->budget + (uint32_t)n > BUDGET_MAX ? BUDGET_MAX : c->budget + (uint32_t)n;
}
static int players_in(void) {
    int n = 0;
    for (int i = 0; i < g_max; i++) n += g_c[i].used && PLAYS(&g_c[i]);
    return n;
}

// ---- AMP / logs: "[join] NAME (id) ..." when a player starts playing here, "[leave] ..." when they go
static void stamp(char *t, size_t n) {
    time_t now = time(NULL);
    struct tm tmv;
#ifdef _WIN32
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    strftime(t, n, "%H:%M:%S", &tmv);
}
static void joined(Client *c, bool on) {
    if (c->joined == on) return;
    c->joined = on;
    char n[32], t[16];
    stamp(t, sizeof t);
    printf("[%s] %016llx (%s) %s %s\n", on ? "join" : "leave", (unsigned long long)c->id, player_name(c, n), game_name(c->game), t);
}

// ---- the world's time of day ('I'): seconds of the day in the games' terms. cycle: a day passes as fast as the game's
// own (both games: a day of 24 game hours in 72 real minutes, i.e. 20 game seconds a real second - measured from their
// clocks, hle/world_time.c); HH:MM: always that time. Link servers: none (0xffffffff).
#define GAME_SECONDS_PER_SECOND 20
static uint32_t world_time_now(void) {
    if (g_cfg.mode != 1) return 0xffffffffu;
    int h, m;
    if (sscanf(g_cfg.world_time, "%d:%d", &h, &m) == 2) return (uint32_t)(h * 3600 + m * 60);
    uint64_t t = (uint64_t)time(NULL);  // (the wall clock: every server agrees, restarts don't jump)
    return (uint32_t)((t * GAME_SECONDS_PER_SECOND) % 86400u);
}
static size_t info_packet(uint8_t *b) {  // ('I': at most QUERY_LEN bytes)
    size_t nl = strlen(g_cfg.name);
    if (nl > 40) nl = 40;
    b[0] = 'I', b[1] = VERSION, b[2] = (uint8_t)g_cfg.mode;
    b[3] = (uint8_t)((g_need_auth ? 1 : 0) | (g_have_accounts ? 2 : 0) |
#ifndef LZA_NO_ACCOUNTS
                     (g_have_accounts && accounts_signup_open() ? 4 : 0) |
#endif
                     (g_cfg.teams ? 8 : 0));
    b[4] = 0;
    uint16_t pl = (uint16_t)players_in(), mx = (uint16_t)g_max;
    uint32_t t = world_time_now();
    memcpy(b + 5, &pl, 2), memcpy(b + 7, &mx, 2), memcpy(b + 9, &t, 4);
    b[13] = (uint8_t)nl;
    memcpy(b + 14, g_cfg.name, nl);
    return 14 + nl;
}

// ---- teams
static Team *team_of(const Client *c) { return c->team >= 0 ? &g_team[c->team] : NULL; }
static void team_list_to(Client *c) {  // ('T' 'R': the team as it is, to one member - n 0: in none)
    uint8_t b[16 + TEAM_MAX * (8 + 2 + 32)];
    size_t k = 0;
    b[k++] = 'T', b[k++] = 'R';
    Team *t = team_of(c);
    if (t) memcpy(b + k, t->code, 6);
    else memset(b + k, 0, 6);
    k += 6;
    b[k++] = (uint8_t)(t ? t->n : 0);
    for (int i = 0; t && i < t->n; i++) {
        Client *m = by_id(t->member[i]);
        char nm[32];
        if (m) player_name(m, nm);
        else snprintf(nm, sizeof nm, "?");
        size_t nl = strlen(nm);
        memcpy(b + k, &t->member[i], 8), k += 8;
        b[k++] = i == 0, b[k++] = (uint8_t)nl;
        memcpy(b + k, nm, nl), k += nl;
    }
    send_to(c, b, k);
    c->team_sent = now_ms();
}
static void team_tell(Team *t) {
    for (int i = 0; i < t->n; i++) {
        Client *m = by_id(t->member[i]);
        if (m) team_list_to(m);
    }
}
static void team_leave(Client *c, const char *why) {
    Team *t = team_of(c);
    if (!t) return;
    int k = 0;
    for (int i = 0; i < t->n; i++)
        if (t->member[i] != c->id) t->member[k++] = t->member[i];
    t->n = k;
    c->team = -1;
    if (c->code[0] == 'T') c->code[0] = 0;  // (its team lobby too)
    printf("  %016llx left team %s (%s)%s\n", (unsigned long long)c->id, t->code, why, t->n ? "" : " - the team is gone");
    if (!t->n) t->used = false;
    else team_tell(t);
    if (c->used) team_list_to(c);
}
static void team_err(Client *c, uint8_t why) {
    uint8_t b[3] = {'T', 'E', why};
    send_to(c, b, 3);
}
static void team_make(Client *c) {
    if (!g_cfg.teams) { team_err(c, 3); return; }
    team_leave(c, "made another");
    Team *t = NULL;
    int ti = -1;
    for (int i = 0; i < g_max && !t; i++)
        if (!g_team[i].used) t = &g_team[i], ti = i;
    if (!t) return;
    static const char set[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";  // (no 0/O, 1/I: read out over voice chat)
    for (int tries = 0; tries < 50; tries++) {
        uint8_t r[6];
        random_bytes(r, 6);
        for (int i = 0; i < 6; i++) t->code[i] = set[r[i] % 32];
        t->code[6] = 0;
        bool clash = false;
        for (int i = 0; i < g_max && !clash; i++) clash = g_team[i].used && !strcmp(g_team[i].code, t->code);
        if (!clash) break;
    }
    t->used = true, t->game = c->game, t->n = 1, t->member[0] = c->id;
    c->team = ti;
    printf("  %016llx made team %s (%s)\n", (unsigned long long)c->id, t->code, game_name(c->game));
    team_list_to(c);
}
static void team_join(Client *c, const char *code) {
    if (!g_cfg.teams) { team_err(c, 3); return; }
    char cc[7];
    for (int i = 0; i < 6; i++) cc[i] = (char)toupper((unsigned char)code[i]);
    cc[6] = 0;
    Team *t = NULL;
    int ti = -1;
    for (int i = 0; i < g_max && !t; i++)
        if (g_team[i].used && !strcmp(g_team[i].code, cc)) t = &g_team[i], ti = i;
    if (!t) { team_err(c, 1); return; }
    if (team_of(c) == t) { team_list_to(c); return; }
    if (t->game != c->game) { team_err(c, 4); return; }
    if (t->n >= TEAM_MAX) { team_err(c, 2); return; }
    team_leave(c, "joined another");
    t->member[t->n++] = c->id;
    c->team = ti;
    printf("  %016llx joined team %s (%d players)\n", (unsigned long long)c->id, t->code, t->n);
    team_tell(t);
}
static void team_packet(Client *c, const uint8_t *b, int n) {  // ('T' id op ...)
    if (n < 10) return;
    uint8_t op = b[9];
    Team *t = team_of(c);
    if (op == 'C') team_make(c);
    else if (op == 'J' && n >= 16) team_join(c, (const char *)b + 10);
    else if (op == 'Q') {
        if (t) team_leave(c, "left");
        else team_list_to(c);
    } else if (op == 'L' && n >= 18 && t && t->member[0] == c->id) {  // (the leader hands over)
        uint64_t to;
        memcpy(&to, b + 10, 8);
        for (int i = 1; i < t->n; i++)
            if (t->member[i] == to) {
                t->member[i] = t->member[0], t->member[0] = to;
                printf("  team %s: %016llx leads now\n", t->code, (unsigned long long)to);
                team_tell(t);
                break;
            }
    } else if (op == 'D' && t && n - 10 <= TEAM_DATA_MAX) {
        uint8_t out[3 + 8 + TEAM_DATA_MAX];
        out[0] = 'T', out[1] = 'D';
        memcpy(out + 2, &c->id, 8);
        memcpy(out + 10, b + 10, (size_t)n - 10);
        for (int i = 0; i < t->n; i++) {
            Client *m = by_id(t->member[i]);
            if (m && m != c && PLAYS(m)) send_to(m, out, (size_t)n), g_team_packets++;
        }
    }
}

// A hello that echoed its address's cookie (so 'A' goes to whoever really is there): signed in? Its play ticket's MAC
// over the hello (acct_proto.h) - each hello again: a ticket signed out or expired takes the player out within 2 s
static void hello_auth(Client *c, const uint8_t *b, int n) {
    if (!g_need_auth) return;
    uint8_t st = 1;
    char user[32] = "";
#ifndef LZA_NO_ACCOUNTS
    if (n >= ACCT_HELLO_AUTH_LEN) {
        uint8_t key[16];
        uint64_t mac;
        memcpy(&mac, b + 27, 8);
        st = 2;
        if (accounts_ticket(b + 19, key, user, sizeof user) && acct_siphash(key, b, 27) == mac) st = 0;
        memset(key, 0, sizeof key);
    }
#else
    (void)b, (void)n;
#endif
    bool was = c->in;
    c->in = st == 0;
    if (c->in) snprintf(c->user, sizeof c->user, "%s", user);
    uint8_t a[2] = {'A', st};
    send_to(c, a, sizeof a);
    if (c->auth_said != st + 1 || was != c->in) {
        printf("  %016llx %s%s\n", (unsigned long long)c->id, st == 0 ? "signed in as " : st == 1 ? "not signed in: told to sign in (can't play here)"
               : "its play ticket isn't known (expired / signed out / a restart): told", st == 0 ? c->user : "");
        c->auth_said = st + 1;
    }
    if (was && !c->in) {
        c->code[0] = 0, c->world = false;  // (out: its lobby, the shared world and its team too)
        team_leave(c, "signed out");
    }
}

static void member_list(Client *c) {  // (a lobby member: the others, with their hosting flag; then the lobby's code)
    static uint8_t b[2 + 9 * 64 + 8];
    if (!c->used || !c->code[0] || !PLAYS(c)) return;
    int n = 0;
    b[0] = 'M';
    for (int j = 0; j < g_max && n < 64; j++) {
        Client *o = &g_c[j];
        if (o == c || !o->used || !PLAYS(o) || o->game != c->game || strcmp(o->code, c->code)) continue;
        memcpy(b + 2 + 9 * n, &o->id, 8), b[2 + 9 * n + 8] = o->hosting;
        n++;
    }
    b[1] = (uint8_t)n;
    // (2026-11-18: which lobby - a list still on its way from the one left before isn't taken for the new one's;
    // older clients read only the entries)
    memcpy(b + 2 + 9 * n, c->code, 8);
    send_to(c, b, 2 + 9 * (size_t)n + 8);
}
static void members(void) {  // (every second: each lobby member)
    for (int i = 0; i < g_max; i++) member_list(&g_c[i]);
}
static void lobby_changed(const Client *c) {  // (someone came into a lobby or started / stopped hosting there: its
    for (int i = 0; i < g_max; i++)           //  members hear it now, not up to a second later - a Private Battle's
        if (g_c[i].used && g_c[i].game == c->game && !strcmp(g_c[i].code, c->code)) member_list(&g_c[i]);  // joiner looks right away)
}
static void client_gone(Client *c, const char *why) {
    team_leave(c, why);
    joined(c, false);
    c->used = false;
}

// ---- the console (stdin: a terminal, AMP's console, docker attach): one line at a time, run by the main loop
static pthread_mutex_t g_con_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_con_line[8][512];
static int g_con_n;
static void *console_thread(void *arg) {
    (void)arg;
    char line[512];
    while (!g_stop && fgets(line, sizeof line, stdin)) {
        trim(line);
        if (!line[0]) continue;
        pthread_mutex_lock(&g_con_lock);
        if (g_con_n < 8) snprintf(g_con_line[g_con_n++], sizeof g_con_line[0], "%s", line);
        pthread_mutex_unlock(&g_con_lock);
    }
    return NULL;
}
// Account commands take a moment (the password hash: ~0.1 s) - run on a thread of their own, not the main loop's
typedef struct { char name[64], pw[300]; bool reset, shown; } AdminJob;
static void *admin_thread(void *arg) {
    AdminJob *j = arg;
#ifndef LZA_NO_ACCOUNTS
    char err[160];
    int r = accounts_admin_user(j->name, j->pw, j->reset, err, sizeof err);
    if (r) printf("lzaserver: %s: %s\n", j->reset ? "resetpw" : "adduser", err);
    else if (j->shown) printf("lzaserver: account %s %s - password: %s  (give it to them; they can sign in from the game)\n", err,
                              j->reset ? "has a new password" : "made", j->pw);
    else printf("lzaserver: account %s %s\n", err, j->reset ? "has a new password (signed out everywhere)" : "made");
#endif
    memset(j->pw, 0, sizeof j->pw);
    free(j);
    return NULL;
}
static void console_run(const char *line) {
    char cmd[32] = "", a1[128] = "", a2[300] = "";
    sscanf(line, "%31s %127s %299[^\n]", cmd, a1, a2);
    for (char *q = cmd; *q; q++) *q = (char)tolower((unsigned char)*q);
    if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) {
        printf("lzaserver commands:\n"
               "  players                 who is on the server\n"
               "  adduser NAME [PASSWORD] make an account (no password: a random one is made and shown)\n"
               "  resetpw NAME [PASSWORD] a new password for an account (signed out everywhere)\n"
               "  signups open|closed     new accounts from the game on / off (until a restart: set it in lzaserver.ini)\n"
               "  mode link|world         what the server is for (until a restart: set it in lzaserver.ini)\n"
               "  stop                    stop the server\n");
    } else if (!strcmp(cmd, "players") || !strcmp(cmd, "list") || !strcmp(cmd, "status")) {
        int n = players_in();
        printf("[status] %d players online (of %d), mode %s\n", n, g_max, g_cfg.mode ? "world" : "link");
        for (int i = 0; i < g_max; i++) {
            Client *c = &g_c[i];
            if (!c->used) continue;
            char nm[32];
            Team *t = team_of(c);
            printf("  %-24s %-6s %s%s%s%s%s\n", PLAYS(c) ? player_name(c, nm) : "(not signed in)", game_name(c->game),
                   c->world ? "in the world " : "", c->code[0] == 'B' ? "in a battle room " : c->code[0] ? "in a Link Code lobby " : "",
                   t ? "team " : "", t ? t->code : "", t && t->member[0] == c->id ? " (leads)" : "");
        }
    } else if (!strcmp(cmd, "adduser") || !strcmp(cmd, "resetpw") || !strcmp(cmd, "setpw") || !strcmp(cmd, "passwd")) {
        bool reset = strcmp(cmd, "adduser") != 0;
        if (!g_have_accounts) { printf("lzaserver: this server has no accounts (accounts = none)\n"); return; }
        if (!a1[0]) { printf("lzaserver: %s NAME [PASSWORD]\n", cmd); return; }
        AdminJob *j = calloc(1, sizeof *j);
        if (!j) return;
        snprintf(j->name, sizeof j->name, "%s", a1);
        trim(a2);
#ifndef LZA_NO_ACCOUNTS
        if (a2[0]) snprintf(j->pw, sizeof j->pw, "%s", a2);
        else accounts_random_password(j->pw, sizeof j->pw), j->shown = true;
#endif
        j->reset = reset;
        memset(a2, 0, sizeof a2);
        pthread_t th;
        if (pthread_create(&th, NULL, admin_thread, j)) free(j);
        else pthread_detach(th);
    } else if (!strcmp(cmd, "signups") || !strcmp(cmd, "signup")) {
#ifndef LZA_NO_ACCOUNTS
        if (!g_have_accounts) { printf("lzaserver: this server has no accounts (accounts = none)\n"); return; }
        if (!strcmp(a1, "open") || !strcmp(a1, "closed")) accounts_set_signup(!strcmp(a1, "open"));
        printf("lzaserver: new accounts from the game: %s\n", accounts_signup_open() ? "open" : "closed (adduser NAME makes them)");
#endif
    } else if (!strcmp(cmd, "mode")) {
        if (!strcmp(a1, "link") || !strcmp(a1, "world")) {
            g_cfg.mode = !strcmp(a1, "world");
            if (!g_cfg.mode)
                for (int i = 0; i < g_max; i++) g_c[i].world = false;
        }
        printf("lzaserver: mode %s (players' games follow it within a few seconds; a game started before a change to\n"
               "  world shows the others after its next start)\n", g_cfg.mode ? "world" : "link");
    } else if (!strcmp(cmd, "stop") || !strcmp(cmd, "quit") || !strcmp(cmd, "exit")) {
        g_stop = 1;
    } else printf("lzaserver: unknown command \"%s\" - help lists them\n", cmd);
}

// This PC's address on its network (the one a router forwards to): the source address the system would use to reach
// the internet - a UDP "connect" sends nothing
static bool lan_address(char *out, size_t n) {
    sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == NO_SOCK) return false;
    struct sockaddr_in a = {0}, me = {0};
    a.sin_family = AF_INET, a.sin_port = htons(9);
    inet_pton(AF_INET, "192.0.2.1", &a.sin_addr);  // (TEST-NET-1: never answers; only the route is looked up)
    socklen_t ml = sizeof me;
    bool ok = !connect(s, (struct sockaddr *)&a, sizeof a) && !getsockname(s, (struct sockaddr *)&me, &ml) && me.sin_addr.s_addr;
    if (ok) inet_ntop(AF_INET, &me.sin_addr, out, (socklen_t)n);
    sock_close(s);
    return ok;
}

// One packet from the network (the main loop; LZA_FUZZ: the fuzzer) - every length and value checked here
static uint8_t g_out[65536];
static void on_packet(const uint8_t *buf, int n, const Addr *pfrom, uint64_t now) {
    uint8_t *out = g_out;
    Addr from = *pfrom;
    if (n >= QUERY_LEN && buf[0] == 'Q' && buf[1] == VERSION) {  // (the launcher: what is this server?)
        // (never bigger than the question; and at most 100 answers a second in all: no use as a reflector)
        static uint64_t q_window;
        static int q_count;
        if (now - q_window >= 1000) q_window = now, q_count = 0;
        if (++q_count > 100) return;
        uint8_t ib[QUERY_LEN];
        send_raw(&from, ib, info_packet(ib));
    } else if (n >= 9) {
        uint64_t id;
        memcpy(&id, buf + (buf[0] == 'H' ? 2 : 1), 8);
        Client *c = by_addr(&from);
        if (buf[0] == 'H' && n >= 11 && buf[1] == VERSION) {
            // (the answer: this address's cookie - 9 bytes for a hello of 11 or more, so a forged one gets its
            // "sender" less than it cost; it is also how a client knows the server is there)
            uint8_t ck[9] = {'C'};
            uint64_t v = cookie(&from, id, now / 60000);
            memcpy(ck + 1, &v, 8);
            send_raw(&from, ck, sizeof ck);
            bool echoed = n >= 19 && cookie_ok(&from, id, buf + 11, now);
            if (!c) {
                Client *dup = by_id(id);
                // (an id already in use elsewhere: refused - unless that address has been quiet for REBIND_MS. A
                // player's home router can give them a new port: they keep their id and lobby. An id whose
                // address was verified moves only to an address that is too - its cookie echoed)
                if (dup && !same_addr(&dup->addr, &from)) {
                    if (now - dup->seen < REBIND_MS || (dup->verified && !echoed)) return;
                    char w0[64], w1[64];
                    snprintf(w0, sizeof w0, "%s", who(dup, w1));
                    dup->addr = from, dup->seen = now, dup->verified = echoed, dup->budget = 0, dup->since = now;
                    earn(dup, n - (int)sizeof ck);
                    printf("~ %016llx moved from %s to %s%s\n", (unsigned long long)id, w0, who(dup, w1), echoed ? " (verified)" : "");
                    // (signed in again from there: ids are public - the lobby lists - so a moved id is "in" only
                    // with its play ticket's MAC over the new address's cookie)
                    bool was_in = dup->in;
                    dup->in = false;
                    if (echoed) hello_auth(dup, buf, n);
                    if (g_need_auth && was_in && !dup->in) dup->code[0] = 0, dup->world = false, team_leave(dup, "moved");
                    return;
                }
                for (int i = 0; i < g_max && !c; i++)
                    if (!g_c[i].used) c = &g_c[i];
                if (!c) return;  // (full)
                memset(c, 0, sizeof *c);
                c->used = true, c->id = id, c->addr = from, c->game = buf[10], c->since = now, c->team = -1;
                char w[64];
                printf("+ %016llx %s (%s)%s\n", (unsigned long long)id, who(c, w), game_name(c->game), echoed ? " verified" : "");
            }
            if (c->id == id && echoed && !c->verified) {
                c->verified = true;
                if (now - c->since > 1000 || c->old_logged)
                    printf("  %016llx verified (its cookie echoed)\n", (unsigned long long)id);
            }
            earn(c, n - (int)sizeof ck);  // (the cookie answer has already spent that much of it)
            c->seen = now;
            if (c->id == id && echoed) {
                hello_auth(c, buf, n);
                uint8_t ib[QUERY_LEN];
                send_to(c, ib, info_packet(ib));  // (the server's mode and time: the game follows them)
            }
            if (c->id == id) joined(c, PLAYS(c) && (c->verified || !g_need_auth));
            return;
        }
        if (!c || c->id != id) return;  // (unknown, or speaking for another)
        c->seen = now;
        earn(c, n);
        if (!PLAYS(c)) return;  // (not signed in: nothing it sends goes anywhere)
        if (now - c->window >= 1000) c->window = now, c->count = 0;
        if (++c->count > MAX_PER_SEC) return;
        if (buf[0] == 'L' && n >= 17) {
            char code[9];
            memcpy(code, buf + 9, 8), code[8] = 0;
            bool battle = code[0] == 'B' && strspn(code + 1, "0123456789") == 7;  // (a Private Battle room's)
            // (its team's lobby, "T" + the team's code + "#": only teammates meet there)
            bool team = code[0] == 'T' && code[7] == '#' && team_of(c) && !memcmp(code + 1, team_of(c)->code, 6);
            if (strspn(code, "0123456789") != 8 && !battle && !team) return;
            if (strcmp(code, c->code)) {
                memcpy(c->code, code, 9);
                printf("  %016llx in a lobby (%s%s)\n", (unsigned long long)id, game_name(c->game),
                       battle ? ", a Private Battle room" : team ? ", its team's" : "");
                lobby_changed(c);
            }
        } else if (buf[0] == 'P' && n >= 10) {
            uint8_t h = buf[9] ? 1 : 0;
            if (h != c->hosting) c->hosting = h, lobby_changed(c);
        } else if (buf[0] == 'W' && n >= 10) {
            bool on = buf[9] != 0 && g_cfg.mode == 1;  // (a link server has no shared world)
            if (on != c->world) printf("  %016llx %s the shared world (%s)\n", (unsigned long long)id, on ? "in" : "out of", game_name(c->game));
            c->world = on;
        } else if (buf[0] == 'X' && n >= 10 && n <= 9 + 96) {
            if (!c->world || g_cfg.mode != 1) return;
            out[0] = 'X';
            memcpy(out + 1, &id, 8);
            memcpy(out + 9, buf + 9, (size_t)n - 9);
            // (a position packet: type 2, its x y z at payload +16 - runtime/hle/warp.c WorldPkt)
            bool is_pos = n - 9 >= 28 && buf[9] == 2;
            if (is_pos) {
                float p[3];
                memcpy(p, buf + 9 + 16, sizeof p);
                if (p[0] == p[0] && p[1] == p[1] && p[2] == p[2] && fabsf(p[0]) < 1e6f && fabsf(p[1]) < 1e6f && fabsf(p[2]) < 1e6f)
                    memcpy(c->pos, p, sizeof p), c->pos_at = now ? now : 1;
            }
            bool crowd = is_pos && c->game < 4 && g_world_n[c->game] > g_cfg.world_crowd, far_due = now >= c->far_next, far_sent = false;
            for (int i = 0; i < g_max; i++) {
                Client *t = &g_c[i];
                if (t == c || !t->used || !PLAYS(t) || !t->world || t->game != c->game) continue;
                if (crowd && world_far(c, t, now)) {
                    if (!far_due) { g_world_held++; continue; }
                    far_sent = true;
                }
                send_to(t, out, (size_t)n);
                g_world_packets++;
            }
            if (far_sent) c->far_next = now + WORLD_FAR_MS;
        } else if (buf[0] == 'D' && n >= 17) {
            uint64_t to;
            memcpy(&to, buf + 9, 8);
            Client *t = by_id(to);
            if (!t || !PLAYS(t) || !c->code[0] || t->game != c->game || strcmp(t->code, c->code)) return;  // (only within a lobby)
            out[0] = 'D';
            memcpy(out + 1, &id, 8);
            memcpy(out + 9, buf + 17, (size_t)n - 17);
            send_to(t, out, (size_t)n - 8);
            g_fwd_packets++, g_fwd_bytes += (uint64_t)n - 17;
        } else if (buf[0] == 'T') {
            team_packet(c, buf, n);
        }
    }
}
#ifndef _WIN32
static void on_signal(int s) { (void)s; g_stop = 1; }
#else
static BOOL WINAPI on_ctrl(DWORD t) { (void)t; g_stop = 1; return TRUE; }
#endif

static void usage(void) {
    fprintf(stderr,
            "lzaserver %s - an online server for PL:A Recomp / PL:Z-A Recomp\n"
            "  lzaserver                       settings from lzaserver.ini (written with the defaults at the first start)\n"
            "  lzaserver --config FILE         another settings file\n"
            "  lzaserver --KEY VALUE ...       any setting of the ini, overriding it: --mode world --port 39200 --name \"...\"\n"
            "            --accounts required|open|none --signups open|closed --data DIR --cert FILE --key FILE\n"
            "            --max_players N --world_time cycle|HH:MM --teams on|off ...\n"
            "            (older flags still work: --max-clients N, --open-play, --no-accounts, --signup, --world-crowd ...)\n"
            "  lzaserver [--data DIR] --add-user NAME     make an account (the password: one line on stdin)\n"
            "Console commands while it runs: help, players, adduser, resetpw, signups, mode, stop.\n", SERVER_VERSION);
}

int main(int argc, char **argv) {
    const char *config = "lzaserver.ini";
    const char *add_user = NULL;
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--config") && i + 1 < argc) config = argv[++i];
        else if (!strcmp(argv[i], "--add-user")) add_user = "";  // (an account made: no settings file written for that)
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { usage(); return 0; }
        else if (!strcmp(argv[i], "--version")) { printf("lzaserver %s\n", SERVER_VERSION); return 0; }
    bool made = false;
    bool ini_bad = load_ini(config, &made, !add_user) != 0;
    for (int i = 1; i < argc; i++) {  // (flags over the ini)
        char err[160];
        const char *a = argv[i];
        if (!strcmp(a, "--config")) { i++; continue; }
        if (!strcmp(a, "--open-play")) { g_cfg.accounts = 1; continue; }
        if (!strcmp(a, "--no-accounts")) { g_cfg.accounts = 0; continue; }
        if (!strcmp(a, "--add-user") && i + 1 < argc) { add_user = argv[++i]; continue; }
        if (a[0] == '-' && a[1] == '-' && i + 1 < argc) {
            char k[64];
            snprintf(k, sizeof k, "%s", a + 2);
            if (set_key(k, argv[i + 1], err, sizeof err)) { i++; continue; }
            fprintf(stderr, "lzaserver: %s: %s\n", a, err);
        } else fprintf(stderr, "lzaserver: what is \"%s\"?\n", a);
        usage();
        return 2;
    }
    if (ini_bad) fprintf(stderr, "lzaserver: fix %s (above) - those lines were left out\n", config);
#ifdef LZA_NO_ACCOUNTS
    g_cfg.accounts = 0;
#endif
    g_max = g_cfg.max_players < 2 ? 2 : g_cfg.max_players > 4096 ? 4096 : g_cfg.max_players;
    g_c = calloc((size_t)g_max, sizeof *g_c);
    g_team = calloc((size_t)g_max, sizeof *g_team);
    if (!g_c || !g_team) return 1;
    for (int i = 0; i < g_max; i++) g_c[i].team = -1;
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SetConsoleCtrlHandler(on_ctrl, TRUE);
#else
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);
#endif
    random_bytes(g_key, sizeof g_key);
    setvbuf(stdout, NULL, _IOLBF, 0);
#ifndef LZA_NO_ACCOUNTS
    AccountsOptions ao = {0};
    snprintf(ao.data, sizeof ao.data, "%s", g_cfg.data);
    snprintf(ao.cert, sizeof ao.cert, "%s", g_cfg.cert);
    snprintf(ao.key, sizeof ao.key, "%s", g_cfg.key);
    ao.signup = g_cfg.signup, ao.save_max_mb = g_cfg.save_max_mb < 1 ? 1 : g_cfg.save_max_mb;
    ao.versions = g_cfg.save_versions < 1 ? 1 : g_cfg.save_versions, ao.quota_mb = g_cfg.quota_mb, ao.max_accounts = g_cfg.max_accounts;
    if (add_user) return accounts_add_user(&ao, add_user);
#else
    if (add_user) { fprintf(stderr, "lzaserver: built without accounts\n"); return 2; }
#endif
    if (made) printf("lzaserver: first start - wrote %s with the default settings (edit it and restart to change them)\n", config);
    g_s = lza_listen(SOCK_DGRAM, g_cfg.bind, g_cfg.port, &g_fam);
    if (g_s == NO_SOCK) {
        fprintf(stderr, "lzaserver: can't use UDP port %d%s (another program on it? another lzaserver?)\n", g_cfg.port,
                g_cfg.bind[0] ? " on that address" : "");
        return 1;
    }
    printf("lzaserver %s: \"%s\" - %s\n", SERVER_VERSION, g_cfg.name,
           g_cfg.mode ? "WORLD server: Link Play, and everyone sees everyone in the field (time of day: the server's)"
                      : "LINK server: Link Trades and Private Battles by Link Code");
#ifndef LZA_NO_ACCOUNTS
    if (g_cfg.accounts) {
        ao.port = g_cfg.port;
        snprintf(ao.bind, sizeof ao.bind, "%s", g_cfg.bind);
        if (accounts_start(&ao)) return 1;
        g_have_accounts = true;
        g_need_auth = g_cfg.accounts == 2;
        printf(g_need_auth ? "lzaserver: playing here needs an account on this server (made in the game: Options > Online)\n"
                           : "lzaserver: anyone may play here (accounts = open); accounts keep saves\n");
    } else
#endif
        printf("lzaserver: no accounts (accounts = none): anyone may play here, no save sync\n");
    char lan[64] = "";
    bool have_lan = lan_address(lan, sizeof lan);
    printf("lzaserver: UDP%s port %d (%s), up to %d players, teams %s\n", g_have_accounts ? " + TCP" : "", g_cfg.port,
           g_fam == AF_INET6 ? (g_cfg.bind[0] ? "IPv6" : "IPv6 and IPv4") : "IPv4", g_max, g_cfg.teams ? "on" : "off");
    printf("lzaserver: players from other homes: forward port %d (%s) on your router to this PC%s%s%s, then share\n"
           "  <your public IP address or domain>:%d  (players on this network: %s:%d)\n",
           g_cfg.port, g_have_accounts ? "UDP AND TCP" : "UDP", have_lan ? " (" : "", have_lan ? lan : "", have_lan ? ")" : "",
           g_cfg.port, have_lan ? lan : "<this PC's address>", g_cfg.port);
    pthread_t con;
    if (!pthread_create(&con, NULL, console_thread, NULL)) pthread_detach(con);
    printf("lzaserver ready on port %d - type help for commands\n", g_cfg.port);
    static uint8_t buf[65536];
    uint64_t last_list = 0, last_stats = now_ms();
    while (!g_stop) {
        {
            char lines[8][512];
            int n;
            pthread_mutex_lock(&g_con_lock);
            n = g_con_n;
            memcpy(lines, g_con_line, sizeof lines);
            g_con_n = 0;
            memset(g_con_line, 0, sizeof g_con_line);
            pthread_mutex_unlock(&g_con_lock);
            for (int i = 0; i < n; i++) console_run(lines[i]);
            memset(lines, 0, sizeof lines);
        }
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(g_s, &rd);
        struct timeval tv = {0, 200000};
        int r = select((int)g_s + 1, &rd, NULL, NULL, &tv);
        uint64_t now = now_ms();
        if (r > 0 && FD_ISSET(g_s, &rd)) {
            struct sockaddr_storage fs;
            socklen_t fl = sizeof fs;
            int n = (int)recvfrom(g_s, (char *)buf, sizeof buf, 0, (struct sockaddr *)&fs, &fl);
            Addr from;
            addr_in(&from, &fs);
            if (n > 0) on_packet(buf, n, &from, now);
        }
        if (now - last_list >= 1000) {
            last_list = now;
            for (int i = 0; i < g_max; i++) {
                Client *c = &g_c[i];
                if (c->used && now - c->seen > IDLE_MS) {
                    printf("- %016llx (gone)%s\n", (unsigned long long)c->id, c->verified ? "" : " - never verified");
                    client_gone(c, "gone");
                } else if (c->used && !c->verified && !c->old_logged && now - c->since > OLD_CLIENT_MS) {
                    c->old_logged = true;
                    char w[64];
                    printf("  %016llx %s: no cookie echoed - an older client (or a forged address): sent at most what it sends\n",
                           (unsigned long long)c->id, who(c, w));
                } else if (c->used && c->team >= 0 && now - c->team_sent >= TEAM_LIST_MS) team_list_to(c);
            }
            members();
            memset(g_world_n, 0, sizeof g_world_n);
            for (int i = 0; i < g_max; i++)
                if (g_c[i].used && g_c[i].world && PLAYS(&g_c[i]) && g_c[i].game < 4) g_world_n[g_c[i].game]++;
        }
        if (now - last_stats >= 60000) {
            int nc = players_in();
            printf("[status] %d players online\n", nc);
            if (g_fwd_packets || g_world_packets || g_team_packets)
                printf("  %llu packets (%llu bytes) passed on in lobbies, %llu in the shared world, %llu between teammates in the last minute%s\n",
                       (unsigned long long)g_fwd_packets, (unsigned long long)g_fwd_bytes, (unsigned long long)g_world_packets,
                       (unsigned long long)g_team_packets, g_trimmed ? " (some kept from unverified addresses)" : "");
            if (g_trimmed) printf("  %llu bytes not sent to unverified addresses (over what they sent)\n", (unsigned long long)g_trimmed);
            if (g_world_held) printf("  %llu shared-world position packets not sent to players far away (a crowd: world_crowd)\n",
                                     (unsigned long long)g_world_held);
            g_fwd_packets = g_fwd_bytes = g_world_packets = g_trimmed = g_world_held = g_team_packets = 0, last_stats = now;
        }
    }
    for (int i = 0; i < g_max; i++)
        if (g_c[i].used) joined(&g_c[i], false);
    printf("lzaserver stopped\n");
    fflush(stdout);
    return 0;
}
