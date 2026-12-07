// libFuzzer harness: lzaserver's UDP packet handling (on_packet) with up to 4 fake addresses, time moving on, hellos'
// cookies put right (so the fuzzer gets past them), the once-a-second work in between. Build + run: fuzz/run.sh
#define main lzaserver_main
#include "../lzaserver.c"
#undef main

static void tick(uint64_t now) {  // (main's once-a-second part)
    for (int i = 0; i < g_max; i++) {
        Client *c = &g_c[i];
        if (c->used && now - c->seen > IDLE_MS) client_gone(c, "gone");
        else if (c->used && c->team >= 0 && now - c->team_sent >= TEAM_LIST_MS) team_list_to(c);
    }
    members();
    memset(g_world_n, 0, sizeof g_world_n);
    for (int i = 0; i < g_max; i++)
        if (g_c[i].used && g_c[i].world && PLAYS(&g_c[i]) && g_c[i].game < 4) g_world_n[g_c[i].game]++;
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    static bool init;
    if (!init) {
        init = true;
        g_max = 6;
        g_c = calloc((size_t)g_max, sizeof *g_c);
        g_team = calloc((size_t)g_max, sizeof *g_team);
        g_s = NO_SOCK;  // (sendto fails: nothing leaves)
        setvbuf(stdout, NULL, _IOFBF, 1 << 16);
        freopen("/dev/null", "w", stdout);
    }
    memset(g_c, 0, (size_t)g_max * sizeof *g_c);
    memset(g_team, 0, (size_t)g_max * sizeof *g_team);
    for (int i = 0; i < g_max; i++) g_c[i].team = -1;
    if (n < 1) return 0;
    g_need_auth = d[0] & 1, g_cfg.mode = (d[0] >> 1) & 1, g_cfg.world_crowd = d[0] & 4 ? 0 : 16, g_cfg.teams = !(d[0] & 8);
    Addr addrs[4];
    for (int k = 0; k < 4; k++) {
        memset(&addrs[k], 0, sizeof addrs[k]);
        addrs[k].sin6_family = AF_INET6;
        addrs[k].sin6_addr.s6_addr[10] = addrs[k].sin6_addr.s6_addr[11] = 0xff;
        addrs[k].sin6_addr.s6_addr[12] = 10, addrs[k].sin6_addr.s6_addr[15] = (uint8_t)(k + 1);
        addrs[k].sin6_port = htons((uint16_t)(40000 + k));
    }
    if (d[0] & 0x10) addrs[3].sin6_addr.s6_addr[10] = 0x20;  // (an IPv6 one)
    uint64_t now = 1000000;
    size_t i = 1;
    static uint8_t pkt[2048];
    while (i + 2 <= n) {
        size_t len = d[i] | (d[i + 1] & 0x7) << 8;
        uint8_t meta = d[i + 1];
        i += 2;
        if (i + len > n) len = n - i;
        memcpy(pkt, d + i, len);
        i += len;
        uint8_t m2 = len ? pkt[len - 1] : 0;
        const Addr *from = &addrs[m2 & 3];
        now += (uint64_t)(meta >> 3) * 250;
        if ((m2 & 0x80) && len >= 19 && pkt[0] == 'H') {  // (its cookie made right)
            uint64_t id, v;
            memcpy(&id, pkt + 2, 8);
            v = cookie(from, id, now / 60000);
            memcpy(pkt + 11, &v, 8);
        }
        on_packet(pkt, (int)len, from, now);
        if (m2 & 0x40) tick(now);
    }
    tick(now + 20000);  // (everyone gone: teams emptied)
    return 0;
}
