// Z-A's missions for teams (runtime/team.h, hle/team.c): main / side / DLC missions are quests whose stage is a work of
// the game's (SYS_WORK_QUEST_7, SYS_WORK_MAINQUEST_03_01 ...: 0 not open, 1 open, 10..254 the stages, 255 complete -
// read and written in place: hle/warp.c warp_work), the step table (hle/za_missions_table.inc: which stage is an action,
// may it be shared, its marker, the rewards) and the words from the game's own message files (questlist_*.dat in
// data.trpfs, read with the game's own Oodle on its thread: oodle_server.c trinity_read_file). Research:
// testout/mp1206/missions-research.md. The mission we're on: the one whose stage last moved, else the story's current.
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../platform.h"
#include "../rt.h"
#include "../team.h"
#include "missiontable.h"

#include "za_missions_table.inc"  // (k_missions: tools/missions/gen_tables.py)

int warp_work(const char *name, int set, int64_t value, int64_t *out);  // (hle/warp.c)
bool warp_player_now(float pos[3], float *yaw);                         // (hle/warp.c)
int newnpc_object_pos(const char *name, float out[3]);                  // (hle/newnpc.c)
int za_script(const char *code);                                        // (hle/za_script.c)
int za_gamethread(void (*fn)(Cpu *, void *), void *arg);
uint8_t *trinity_read_file(Cpu *c, const char *path, size_t *n);        // (oodle_server.c)
int msg_line(const uint8_t *dat, size_t dn, const uint8_t *tbl, size_t tn, uint64_t hash, char *out, size_t cap);
uint64_t msg_fnv64(const char *s);

#define MAXQ 640
typedef struct { char id[40], work[48], cat[8]; int value; uint64_t changed; } Quest;
static Quest g_q[MAXQ];
static int g_nq;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static void load(void) {
    mt_load(k_missions);
    for (int i = 0; i < mt_count() && g_nq < MAXQ; i++) {
        const MtRow *r = mt_row(i);
        if (g_nq && !strcmp(g_q[g_nq - 1].id, r->id)) continue;
        snprintf(g_q[g_nq].id, sizeof g_q[0].id, "%s", r->id);
        snprintf(g_q[g_nq].work, sizeof g_q[0].work, "%s", r->work);
        snprintf(g_q[g_nq].cat, sizeof g_q[0].cat, "%s", r->cat);
        g_q[g_nq].value = -1;
        g_nq++;
    }
    LOG("[team] Z-A missions: %d quests, %d steps in the table\n", g_nq, mt_count());
}
static Quest *quest(const char *id) {
    for (int i = 0; i < g_nq; i++)
        if (!strcmp(g_q[i].id, id)) return &g_q[i];
    return NULL;
}
static uint64_t ms_now(void) { return plat_now_ns() / 1000000ull; }

// ---- moves of ours (runtime/team.h missions_moved: the leader says each to the team)
typedef struct { char id[40]; int from, to; } Moved;
static Moved g_moved[16];
static int g_mh, g_mt;  // (under g_lock)
static void moved_push(const char *id, int from, int to) {
    Moved *m = &g_moved[g_mt];
    snprintf(m->id, sizeof m->id, "%s", id), m->from = from, m->to = to;
    g_mt = (g_mt + 1) % 16;
    if (g_mt == g_mh) g_mh = (g_mh + 1) % 16;  // (full: the oldest dropped)
}
int missions_moved(char *id, size_t n, int *from, int *to) {
    pthread_mutex_lock(&g_lock);
    int got = g_mh != g_mt;
    if (got) snprintf(id, n, "%s", g_moved[g_mh].id), *from = g_moved[g_mh].from, *to = g_moved[g_mh].to, g_mh = (g_mh + 1) % 16;
    pthread_mutex_unlock(&g_lock);
    return got;
}

void missions_frame(void) {
    pthread_once(&g_once, load);
    static uint64_t last;
    uint64_t now = ms_now();
    if (now - last < 1000) return;
    last = now;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_nq; i++) {
        int64_t v = -1;
        if (!warp_work(g_q[i].work, 0, 0, &v)) continue;  // (the work manager not up: a loading screen, the title)
        if (g_q[i].value >= 0 && v != g_q[i].value) g_q[i].changed = now;
        if (g_q[i].value >= 1 && v > g_q[i].value) moved_push(g_q[i].id, g_q[i].value, (int)v);  // (a step done; 255 completed)
        g_q[i].value = (int)v;
    }
    pthread_mutex_unlock(&g_lock);
}

int missions_current(MissionNow *out) {
    pthread_once(&g_once, load);
    pthread_mutex_lock(&g_lock);
    Quest *best = NULL;
    for (int i = 0; i < g_nq; i++) {  // (the one whose stage moved last)
        Quest *q = &g_q[i];
        if (q->value >= 10 && q->value < 255 && q->changed && (!best || q->changed > best->changed)) best = q;
    }
    for (int i = 0; i < g_nq && !best; i++)  // (else the story's: the first main mission under way)
        if (!strcmp(g_q[i].cat, "main") && g_q[i].value >= 10 && g_q[i].value < 255) best = &g_q[i];
    for (int i = g_nq - 1; i >= 0 && !best; i--)
        if (g_q[i].value >= 10 && g_q[i].value < 255) best = &g_q[i];
    Quest q;
    if (best) q = *best;
    pthread_mutex_unlock(&g_lock);
    if (!best) return 0;
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%s", q.id);
    out->stage = q.value;
    const MtRow *r = mt_find(q.id, q.value);
    if (r) {
        if (r->have_xyz) memcpy(out->xyz, r->xyz, 12), out->have_xyz = 1;
        else if (!strncmp(r->target, "npc_", 4) && newnpc_object_pos(r->target, out->xyz)) out->have_xyz = 1;  // (loaded near us)
    }
    return 1;
}

static bool work_of(const char *id, char *work, size_t n) {
    pthread_once(&g_once, load);
    pthread_mutex_lock(&g_lock);
    Quest *q = quest(id);
    if (q) snprintf(work, n, "%s", q->work);
    pthread_mutex_unlock(&g_lock);
    return q && work[0];
}
int missions_stage(const char *id) {
    char work[48];
    int64_t v;
    if (!work_of(id, work, sizeof work) || !warp_work(work, 0, 0, &v)) return -1;
    return (int)v;
}

int missions_set_stage(const char *id, int stage) {
    char work[48];
    if (!work_of(id, work, sizeof work) || stage < 1 || stage > 255) return 0;
    int64_t was = -1;
    warp_work(work, 0, 0, &was);
    int ok = warp_work(work, 1, stage, NULL);
    LOG("[team] %s (%s): %lld -> %d%s\n", id, work, (long long)was, stage, ok ? "" : " - not written (no work manager)");
    return ok;
}

int missions_step_kind(const char *id, int stage, int *share) {
    pthread_once(&g_once, load);
    const MtRow *r = mt_find(id, stage);
    *share = r ? r->share : 0;
    return r ? r->kind : 0;
}

void missions_give_rewards(const char *id) {
    pthread_once(&g_once, load);
    char b[128];
    snprintf(b, sizeof b, "%s", mt_rewards(id));
    for (char *t = b, *e; t && *t; t = e) {
        e = strchr(t, ';');
        if (e) *e++ = 0;
        int a = 0, n = 1;
        if (sscanf(t, "money:%d", &a) == 1 && a > 0) {
            int64_t m = 0;
            int64_t after = -1;
            if (warp_work("money", 0, 0, &m)) {
                warp_work("money", 1, m + a, NULL), warp_work("money", 0, 0, &after);
                LOG("[team] reward: %d money (%lld -> %lld)\n", a, (long long)m, (long long)after);
            } else
                LOG("[team] reward: %d money NOT given - the purse can't be read safely now (hle/warp.c money_addr)\n", a);
        } else if (sscanf(t, "item:%dx%d", &a, &n) >= 1 && a > 0 && n > 0 && n < 1000) {
            char code[96];
            snprintf(code, sizeof code, "C0C062DE5AED06885.SB01A9B29CD4CC6CB(%d, %d) return 1", a, n);  // (AddItem: hle/modapi.c)
            za_script(code);
            LOG("[team] reward: item %d x%d\n", a, n);
        }
    }
}

// ---- the words: the mission list's message files (English), read once on the game's thread
typedef struct { uint8_t *dat, *tbl; size_t dn, tn; } Msg;
static Msg g_msg[4];
static volatile int g_msg_state;  // (0 not asked, 1 asked, 2 read)
static void msg_load(Cpu *c, void *arg) {
    (void)arg;
    static const char *names[4] = {"common/questlist_main", "common/questlist_sub", "common/questlist_mj", "sk/questlist_dlc"};
    int got = 0;
    for (int i = 0; i < 4; i++) {
        char p[160];
        snprintf(p, sizeof p, "ik_message/dat/English/%s.dat", names[i]);
        g_msg[i].dat = trinity_read_file(c, p, &g_msg[i].dn);
        snprintf(p, sizeof p, "ik_message/dat/English/%s.tbl", names[i]);
        g_msg[i].tbl = trinity_read_file(c, p, &g_msg[i].tn);
        got += g_msg[i].dat && g_msg[i].tbl;
    }
    LOG("[team] the mission list's words: %d of 4 files read\n", got);
    g_msg_state = 2;
}
static bool words(const char *label, char *out, size_t n) {
    if (!label[0] || g_msg_state != 2) return false;
    uint64_t h = msg_fnv64(label);
    for (int i = 0; i < 4; i++)
        if (msg_line(g_msg[i].dat, g_msg[i].dn, g_msg[i].tbl, g_msg[i].tn, h, out, n)) return true;
    return false;
}
int missions_text(const char *id, int stage, char *title, size_t tn, char *text, size_t xn) {
    pthread_once(&g_once, load);
    if (!g_msg_state && za_gamethread(msg_load, NULL)) g_msg_state = 1;
    const MtRow *r = mt_find(id, stage), *r0 = mt_find(id, -1);
    bool a = r0 && words(r0->title, title, tn), b = r && words(r->objective, text, xn);
    if (!a) {
        const char *u = strrchr(id, '_');
        int num = u ? atoi(u + 1) : 0;
        if (!strncmp(id, "sub_", 4)) snprintf(title, tn, "Side Mission %d", num);
        else if (!strncmp(id, "main_", 5)) snprintf(title, tn, "Main Mission");
        else snprintf(title, tn, "%s", id);
    }
    if (!b) {
        int k = r ? r->kind : 0;
        snprintf(text, xn, "%s", k == 'D' ? "Win the battle at the marker" : k == 'C' ? "Catch the Pokemon at the marker"
                                 : k == 'R' ? "Go to the marker" : k == 'G' ? "Find it at the marker" : k == 'T' ? "Talk to them at the marker"
                                                                                                         : "Follow the marker");
    }
    return a || b;
}

int missions_where(char *map, size_t n, float xyz[3]) {
    if (n) map[0] = 0;  // (Z-A: the level isn't known here - hle/team.c shows the marker by distance)
    return warp_player_now(xyz, NULL) ? 1 : 0;
}
