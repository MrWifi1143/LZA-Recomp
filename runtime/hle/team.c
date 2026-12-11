// Teams: the leader's missions shared with the teammates (2026-12-06, the design: Fallout 76's teams). Same file in both
// games; each game's missions are read and moved by its own file (hle/za_missions.c, hle/pla_missions.c: runtime/team.h).
//
// - The leader's game says, once a second over the team channel (the relay plugin's larecomp_team_send, through the
//   server to the teammates only), which mission it is on, at which stage, and where its marker is.
// - Teammates see it: the HUD's "SHARING" line (whose mission, its objective - in their own game's words) and a marker
//   at the objective when they are in the same place (a sign over the spot, runtime/bubble.h).
// - When the leader's mission moves on (a stage done, or completed), the leader's game says so (3 times, a second
//   apart: a lost packet doesn't lose it). A teammate whose OWN game is on the same mission at that same stage moves on
//   too - but only for an action step (catch, defeat, collect, reach a place: the step table, hle/<game>_missions.c);
//   talks and cutscenes stay each player's own. Everyone else in the team who helped gets the mission's rewards when
//   it's completed. Nothing else is written: story flags are never copied between saves.
// - Trades and battles: a teammate's Link Code / passcode box is filled in (contrib/steamrelay, hle/swkbd.c).
// Inert unless the relay plugin has a server and the player is in a team.
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../bubble.h"
#include "../hle.h"
#include "../rt.h"
#include "../platform.h"
#include "../team.h"

void *plugins_symbol(const char *name);
void menu_notice_for(const char *text, unsigned ms);

static int (*p_get)(TeamView *);
static int (*p_cmd)(int, const char *);
static int (*p_err)(void);
static uint64_t (*p_self)(void);
static void (*p_send)(const void *, size_t);
static int (*p_recv)(uint64_t *, void *, size_t);
static int g_looked;
static void look(void) {
    if (g_looked) return;
    g_looked = 1;
    p_get = (int (*)(TeamView *))plugins_symbol("larecomp_team_get");
    p_cmd = (int (*)(int, const char *))plugins_symbol("larecomp_team_cmd");
    p_err = (int (*)(void))plugins_symbol("larecomp_team_error");
    p_self = (uint64_t (*)(void))plugins_symbol("larecomp_team_self");
    p_send = (void (*)(const void *, size_t))plugins_symbol("larecomp_team_send");
    p_recv = (int (*)(uint64_t *, void *, size_t))plugins_symbol("larecomp_team_recv");
    if (!p_get || !p_cmd || !p_self || !p_send || !p_recv) p_get = NULL;
}

// ---- the overlay
static char g_err[160];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
int team_ui_available(void) {
    look();
    int (*state)(char *, size_t) = (int (*)(char *, size_t))plugins_symbol("larecomp_server_state");
    return p_get && state && state(NULL, 0) != 0;
}
int team_ui_get(TeamView *out, uint64_t *self) {
    look();
    if (!p_get) return 0;
    if (self) *self = p_self();
    int e = p_err ? p_err() : 0;
    if (e) {
        pthread_mutex_lock(&g_lock);
        snprintf(g_err, sizeof g_err, "%s", e == 1 ? "No team has that code." : e == 2 ? "That team is full (4 players)."
                                            : e == 3 ? "This server has teams switched off." : "That team plays the other game.");
        pthread_mutex_unlock(&g_lock);
    }
    return p_get(out);
}
void team_ui_make(void) { look(); if (p_cmd) p_cmd('C', NULL); }
void team_ui_join(const char *code) {
    look();
    char c[7] = "";
    int k = 0;
    for (const char *q = code; q && *q && k < 6; q++)
        if ((*q >= 'A' && *q <= 'Z') || (*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9')) c[k++] = (char)(*q >= 'a' && *q <= 'z' ? *q - 32 : *q);
    c[k] = 0;
    if (k != 6) {
        pthread_mutex_lock(&g_lock);
        snprintf(g_err, sizeof g_err, "A team code has 6 letters / digits.");
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (p_cmd) p_cmd('J', c);
}
void team_ui_leave(void) { look(); if (p_cmd) p_cmd('Q', NULL); }
void team_ui_lead(uint64_t id) {
    look();
    char h[20];
    snprintf(h, sizeof h, "%016llx", (unsigned long long)id);
    if (p_cmd) p_cmd('L', h);
}
const char *team_ui_error(void) {
    static char out[160];
    pthread_mutex_lock(&g_lock);
    snprintf(out, sizeof out, "%s", g_err);
    g_err[0] = 0;
    pthread_mutex_unlock(&g_lock);
    return out;
}

// ---- sharing
// Team channel messages (after the plugin's own 'P'): 'M' 1 stage have_xyz x y z maplen map idlen id  (the leader's
// mission, each second); 'A' 1 from to idlen id (it moved on: from -> to, 255 completed)
typedef struct {
    uint64_t from;
    char id[40], map[32];
    int stage, have_xyz;
    float xyz[3];
    uint64_t at;  // (ms)
} Share;
static Share g_share;
static char g_lead_name[32];
static int g_own;  // (how it stands for us: 0 not on it / other stage, 1 the same stage, 2 we lead)
static int g_marker;  // (the bubble over the objective)
static uint64_t ms_now(void) { return plat_now_ns() / 1000000ull; }

static size_t put_str(uint8_t *b, size_t k, const char *s, size_t max) {
    size_t n = strlen(s);
    if (n > max) n = max;
    b[k++] = (uint8_t)n;
    memcpy(b + k, s, n);
    return k + n;
}
static bool get_str(const uint8_t *b, size_t n, size_t *k, char *out, size_t cap) {
    if (*k >= n) return false;
    size_t l = b[(*k)++];
    if (*k + l > n || l >= cap) return false;
    memcpy(out, b + *k, l), out[l] = 0;
    for (size_t i = 0; i < l; i++)
        if ((unsigned char)out[i] < 0x20) out[i] = '_';
    *k += l;
    return true;
}

static void leader_said_move(uint64_t from, const char *id, int s0, int s1) {  // (a teammate's game: the leader's mission moved on)
    static struct { uint64_t from; char id[40]; int s1; } seen[16];
    static int nseen;
    for (int i = 0; i < 16; i++)
        if (seen[i].from == from && seen[i].s1 == s1 && !strcmp(seen[i].id, id)) return;  // (said 3 times: once is enough)
    seen[nseen % 16].from = from, seen[nseen % 16].s1 = s1, snprintf(seen[nseen % 16].id, sizeof seen[0].id, "%s", id), nseen++;
    int mine = missions_stage(id), share = 0, kind = missions_step_kind(id, s0, &share);
    char title[96] = "", text[8];
    missions_text(id, s0, title, sizeof title, text, sizeof text);
    char t[300];
    if (mine == s0 && share && (kind == 'D' || kind == 'C' || kind == 'R' || kind == 'G')) {
        missions_set_stage(id, s1);
        if (s1 == 255) missions_give_rewards(id);
        snprintf(t, sizeof t, "Team: %s - your mission moved on with %s's (the same step)", title[0] ? title : id, g_lead_name);
        LOG("[team] %s stage %d -> %d done by the leader: ours was at the same action step (%c) - moved on too\n", id, s0, s1, kind);
        menu_notice_for(t, 6000);
    } else if (s1 == 255) {
        missions_give_rewards(id);
        snprintf(t, sizeof t, "Team: %s's mission is done (%s) - rewards for helping", g_lead_name, title[0] ? title : id);
        LOG("[team] %s completed by the leader: rewards for helping (ours: stage %d)\n", id, mine);
        menu_notice_for(t, 6000);
    } else
        LOG("[team] %s stage %d -> %d done by the leader: ours %d, step kind %c%s - nothing to move\n", id, s0, s1, mine,
            kind ? kind : '?', share ? "" : " (not shared)");
}

static void tick(void) {
    TeamView tv;
    int n = p_get(&tv);
    uint64_t self = p_self(), now = ms_now();
    uint64_t lead = 0;
    for (int i = 0; i < n && i < 4; i++)
        if (tv.lead[i]) lead = tv.id[i], snprintf(g_lead_name, sizeof g_lead_name, "%s", tv.name[i]);
    uint8_t m[220];
    uint64_t from;
    int len;
    while ((len = p_recv(&from, m, sizeof m)) > 0) {  // (what the teammates said)
        if (from == self || from != lead) continue;  // (only the leader's mission is shared)
        size_t k = 2;
        if (m[0] == 'M' && len >= 18 && m[1] == 1) {
            Share s = {0};
            s.from = from, s.stage = m[2], s.have_xyz = m[3];
            memcpy(s.xyz, m + 4, 12);
            k = 16;
            if (!get_str(m, (size_t)len, &k, s.map, sizeof s.map) || !get_str(m, (size_t)len, &k, s.id, sizeof s.id)) continue;
            if (!isfinite(s.xyz[0]) || !isfinite(s.xyz[1]) || !isfinite(s.xyz[2])) s.have_xyz = 0;
            s.at = now;
            pthread_mutex_lock(&g_lock);
            bool changed = strcmp(s.id, g_share.id) || s.stage != g_share.stage;
            g_share = s;
            pthread_mutex_unlock(&g_lock);
            int mine = missions_stage(s.id);
            g_own = mine == s.stage ? 1 : 0;  // (ours may move too: every time)
            if (changed) LOG("[team] the leader's mission: %s stage %d (ours: %d)\n", s.id, s.stage, mine);
        } else if (m[0] == 'A' && len >= 6 && m[1] == 1) {
            int s0 = m[2], s1 = m[3];
            char id[40];
            k = 4;
            if (get_str(m, (size_t)len, &k, id, sizeof id) && s1 > s0) leader_said_move(from, id, s0, s1);
        }
    }
    if (n < 2 || lead != self) {  // (our missions' moves are only said when we lead a team: else forgotten)
        char mid[40];
        int f, t;
        while (missions_moved(mid, sizeof mid, &f, &t)) {}
    }
    if (n < 2) {  // (no team, or alone in it: nothing shared)
        pthread_mutex_lock(&g_lock);
        g_share.id[0] = 0;
        pthread_mutex_unlock(&g_lock);
        if (g_marker) bubble_hide(g_marker), g_marker = 0;
        return;
    }
    if (lead == self) {  // ---- we lead: our mission, each second; its moves, 3 times each
        // (every mission of ours that moves on is said, not only the one shown: before 2026-12-10 only the shown one was,
        // so a side mission the leader had taken in an earlier session - the story's mission shown - was finished
        // without a word to the team: no step for a teammate at the same stage, no rewards)
        static uint64_t sent;
        static struct { char id[40]; int s0, s1, n; uint64_t at; } said[8];
        char mid[40];
        int f, t;
        while (missions_moved(mid, sizeof mid, &f, &t)) {
            int k = 0;
            for (int i = 1; i < 8; i++)
                if (said[i].n < said[k].n) k = i;  // (a free slot, else the one said most)
            snprintf(said[k].id, sizeof said[k].id, "%s", mid), said[k].s0 = f, said[k].s1 = t, said[k].n = 3, said[k].at = 0;
            LOG("[team] our mission %s moved on: %d -> %d (said to the team)\n", mid, f, t);
        }
        if (now - sent >= 1000) {
            sent = now;
            MissionNow mn;
            if (missions_current(&mn)) {
                uint8_t b[200] = {'M', 1, (uint8_t)mn.stage, (uint8_t)(mn.have_xyz ? 1 : 0)};
                memcpy(b + 4, mn.xyz, 12);
                size_t k = put_str(b, 16, mn.map, 31);
                k = put_str(b, k, mn.id, 39);
                p_send(b, k);
            }
        }
        for (int i = 0; i < 8; i++)
            if (said[i].n > 0 && now - said[i].at >= 1000) {
                uint8_t b[64] = {'A', 1, (uint8_t)said[i].s0, (uint8_t)said[i].s1};
                size_t k = put_str(b, 4, said[i].id, 39);
                p_send(b, k);
                said[i].n--, said[i].at = now;
            }
        pthread_mutex_lock(&g_lock);
        g_share.id[0] = 0;
        pthread_mutex_unlock(&g_lock);
        g_own = 2;
        if (g_marker) bubble_hide(g_marker), g_marker = 0;
        return;
    }
    // ---- a teammate: the leader's objective marked where we are
    static uint64_t marked;
    Share s;
    pthread_mutex_lock(&g_lock);
    s = g_share;
    pthread_mutex_unlock(&g_lock);
    bool fresh = s.id[0] && now - s.at < 5000;
    char map[32] = "";
    float me[3];
    bool here = fresh && s.have_xyz && missions_where(map, sizeof map, me) && (!s.map[0] || !map[0] || !strcmp(map, s.map));
    if (here && (!s.map[0] || !map[0])) {  // (where the level isn't known (Z-A): near enough to be the same place)
        float dx = s.xyz[0] - me[0], dz = s.xyz[2] - me[2];
        here = dx * dx + dz * dz < 400.0f * 400.0f;
    }
    if (here && now - marked >= 1000) {
        marked = now;
        BubbleTarget t = {0};
        t.kind = BUBBLE_POS, t.owner = BUBBLE_OWNER_MP, t.height = 2.5f;
        memcpy(t.pos, s.xyz, 12);
        float dx = s.xyz[0] - me[0], dz = s.xyz[2] - me[2];
        char txt[96];
        snprintf(txt, sizeof txt, "SHARING - %s (%.0f m)", g_lead_name, sqrtf(dx * dx + dz * dz));
        int id = bubble_show(&t, txt, 2.5f);
        if (id) g_marker = id;
    } else if (!here && g_marker) bubble_hide(g_marker), g_marker = 0;
}

// ---- A world server's time of day (2026-12-06): the server keeps one clock for everyone (lzaserver world_time: the
// games' own pace, 24 game hours in 72 minutes, or a fixed hour); each game's clock is set to it at the start and again
// whenever it is more than 45 game minutes off (game_time_sync: Z-A hle/za_script.c, Arceus hle/pla_npc.c - not while
// Z-A's story holds its clock). Link servers send no time: the game keeps its own.
#include "../online.h"
int game_time_sync(float hour, float tol);
static void world_time_tick(void) {
    static uint64_t at;
    uint64_t now = ms_now();
    if (now - at < 5000) return;
    at = now;
    OnlineInfo oi;
    if (online_server_info(&oi, 0) != 1 || oi.mode != 1 || oi.tod >= 86400u) return;
    // (only with the player in the field for 15 s: not while an area loads - setting Arceus' clock then aborted it)
    static uint64_t in_field_since;
    char map[32];
    float me[3];
    if (!missions_where(map, sizeof map, me)) { in_field_since = 0; return; }
    if (!in_field_since) in_field_since = now;
    if (now - in_field_since < 15000) return;
    static bool said;
    if (!said) said = true, LOG("[world] the time of day follows the server (%.2f h now)\n", oi.tod / 3600.0);
    game_time_sync((float)oi.tod / 3600.0f, 0.75f);
}

// (tests: two copies on one PC, no overlay clicks) LARECOMP_TEAM=make | join:<file holding the code> - made / joined once
// the server answers; the team's code written to <LARECOMP_LIVE>/team_code. LARECOMP_TEAM_SET="<id>=<stage>,..." our
// missions put at those stages once readable (two saves at the same / another stage). LARECOMP_TEAM_STEP="<id>=<to>@<s>":
// s seconds into a team of 2+, our mission moved on to <to> as if its step were done (the leader's side of the test).
static void test_hooks(int n, const TeamView *tv) {
    static int made, set_done, step_done;
    static uint64_t team_since;
    const char *t = getenv("LARECOMP_TEAM"), *live = getenv("LARECOMP_LIVE");
    uint64_t now = ms_now();
    if (t && !made) {
        static uint64_t tried;
        if (n >= 1) made = 1;
        else if (now - tried > 4000) {
            tried = now;
            if (!strcmp(t, "make")) team_ui_make();
            else if (!strncmp(t, "join:", 5)) {
                FILE *f = fopen(t + 5, "r");
                char code[16] = "";
                if (f) { if (!fgets(code, sizeof code, f)) code[0] = 0; fclose(f); }
                code[strcspn(code, "\r\n")] = 0;
                if (code[0]) team_ui_join(code);
            }
        }
    }
    if (live && n >= 1) {
        static char said[8];
        if (strcmp(said, tv->code)) {
            char p[1100];
            snprintf(p, sizeof p, "%s/team_code", live);
            FILE *f = fopen(p, "w");
            if (f) fprintf(f, "%s\n", tv->code), fclose(f);
            snprintf(said, sizeof said, "%s", tv->code);
        }
    }
    const char *set = getenv("LARECOMP_TEAM_SET");
    static uint64_t field_since;  // (the save's own values come with its load: only set once in the field 10 s)
    {
        char mp[32];
        float me[3];
        if (!missions_where(mp, sizeof mp, me)) field_since = 0;
        else if (!field_since) field_since = now;
    }
    if (set && !set_done && field_since && now - field_since > 10000) {
        char b[256], id[40];
        int st;
        snprintf(b, sizeof b, "%s", set);
        bool all = true;
        for (char *q = b, *e; q && *q; q = e) {
            e = strchr(q, ',');
            if (e) *e++ = 0;
            if (sscanf(q, "%39[^=]=%d", id, &st) != 2) continue;
            int cur = missions_stage(id);
            if (cur < 0) { all = false; continue; }
            if (cur != st) missions_set_stage(id, st), all = false;
        }
        if (all) set_done = 1, LOG("[team] test: missions put at %s\n", set);
    }
    if (n >= 2 && !team_since && (!set || set_done)) team_since = now;
    if (n < 2) team_since = 0;
    const char *step = getenv("LARECOMP_TEAM_STEP");
    if (step && !step_done && team_since) {
        char id[40];
        int to, sec;
        if (sscanf(step, "%39[^=]=%d@%d", id, &to, &sec) == 3 && now - team_since >= (uint64_t)sec * 1000) {
            step_done = 1;
            LOG("[team] test: our %s moved on to %d (its step as if done)\n", id, to);
            missions_set_stage(id, to);
        }
    }
}

static void *team_thread(void *arg) {
    (void)arg;
    for (;;) {
        plat_sleep_until_ns(plat_now_ns() + 250000000ull);
        world_time_tick();
        if (getenv("LARECOMP_TEAM") || getenv("LARECOMP_TEAM_SET") || getenv("LARECOMP_TEAM_STEP")) {
            TeamView t2;
            int n2 = p_get(&t2);
            if (n2 >= 1 || getenv("LARECOMP_TEAM_SET")) missions_frame();
            test_hooks(n2, &t2);
        }
        TeamView tv;
        if (p_get(&tv) >= 1) missions_frame();
        tick();
    }
    return NULL;
}
// runtime/main.c, after the plugins are loaded: the thread only when the relay plugin has teams (else nothing at all)
void team_start(void) {
    look();
    if (!p_get) return;
    pthread_t th;
    if (!pthread_create(&th, NULL, team_thread, NULL)) pthread_detach(th);
}

int team_hud(char *title, size_t tn, char *text, size_t xn, char *own, size_t on) {
    Share s;
    pthread_mutex_lock(&g_lock);
    s = g_share;
    pthread_mutex_unlock(&g_lock);
    if (!s.id[0] || ms_now() - s.at > 5000) return 0;
    char mt[96] = "", ob[200] = "";
    missions_text(s.id, s.stage, mt, sizeof mt, ob, sizeof ob);
    snprintf(title, tn, "%s's mission: %s", g_lead_name, mt[0] ? mt : s.id);
    snprintf(text, xn, "%s", ob[0] ? ob : "(follow the marker)");
    int share = 0, kind = missions_step_kind(s.id, s.stage, &share);
    snprintf(own, on, "%s", g_own == 1 && share && (kind == 'D' || kind == 'C' || kind == 'R' || kind == 'G')
                                ? "You're at the same step: yours moves on with it"
                                : g_own == 1 ? "Same step - this one is yours to do (a talk or scene)" : "Help out: rewards when it's done");
    return 1;
}
