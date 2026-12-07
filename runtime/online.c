// The online server's mode for the game (2026-12-06): community servers (contrib/lzaserver) are either LINK servers
// (Link Trades / Private Battles by Link Code) or WORLD servers (everyone on the server sees everyone in the field, and
// the world's time of day is the server's). The server's owner picks; the game follows - there is no setting for it on
// the player's side. Asked of the relay plugin (contrib/steamrelay larecomp_server_info), which hears it from the server
// (lzaserver 'I') and keeps the last mode per server for the next start. No plugin / no server: 0 (offline as always).
// Same file in both games; nothing platform-specific (the PS5 port builds it too).
#include <stddef.h>
#include <stdint.h>
#include "online.h"

void *plugins_symbol(const char *name);

typedef int (*InfoFn)(int *, unsigned *, uint32_t *, char *, size_t, int);
static InfoFn info_fn(void) {
    static InfoFn f;
    static int looked;
    if (!looked) looked = 1, f = (InfoFn)plugins_symbol("larecomp_server_info");
    return f;
}

int online_server_info(OnlineInfo *out, int wait_ms) {
    InfoFn f = info_fn();
    OnlineInfo o = {-1, 0, 0xffffffffu, ""};
    int have = f ? f(&o.mode, &o.flags, &o.tod, o.name, sizeof o.name, wait_ms) : 0;
    if (out) *out = o;
    return have;
}

int online_world_mode(int wait_ms) {
    OnlineInfo o;
    return online_server_info(&o, wait_ms) && o.mode == 1;
}
