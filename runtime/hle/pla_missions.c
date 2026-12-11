// Arceus' missions and requests for teams (runtime/team.h, hle/team.c): each is a request of the quest list, its stage
// a u8 progress per FNV-1a 64 of its name (1 offered, 10.. the stages, 255 done) - read and set through the game's own
// Lua (hle/pla_script.c: GetQuestListManager():GetQuestList():GetProgress / SetProgress), the step table
// (hle/pla_missions_table.inc: which stage is an action, may it be shared, its marker, the rewards) and the words from
// the game's message files (bin/message/English/common/questlist_*.dat, loose in the RomFS: hle/msgfile.c). Research:
// testout/mp1206/missions-research.md. The request we're on: the one whose stage last moved, else the story's current.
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

#include "pla_missions_table.inc"  // (k_missions: tools/missions/gen_tables.py)

int pla_script(const char *code);  // (hle/pla_script.c)
int pla_script_result(int id, char *out, int cap);
int pla_item_give(int item, int n);  // (hle/pla_npc.c)
uint32_t pla_npc_area_tag(void);
bool warp_player_now(float pos[3], float *yaw);  // (hle/warp.c)
void warp_api_start(void);
int msg_line(const uint8_t *dat, size_t dn, const uint8_t *tbl, size_t tn, uint64_t hash, char *out, size_t cap);
uint8_t *romfs_read_all(const char *rel, size_t *n);

#define QL "Global.GetEventScriptManager():GetEventProgressManager():GetQuestListManager():GetQuestList()"
#define MAXQ 200
typedef struct { char id[40], cat[8]; int value, watch, probe; uint64_t changed, seen; } Quest;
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
        snprintf(g_q[g_nq].cat, sizeof g_q[0].cat, "%s", r->cat);
        g_q[g_nq].value = -1;
        g_nq++;
    }
    LOG("[team] Arceus requests: %d, %d steps in the table\n", g_nq, mt_count());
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

// Every 2 s, one job in the game's Lua: every request's progress, back as "name=v;..." - only those under way (1..254)
// and the ones asked about (missions_stage: any value), so the answer stays under the 1 KB a job may return
void missions_frame(void) {
    pthread_once(&g_once, load);
    static int job;
    static uint64_t asked;
    static bool started;
    if (!started) started = true, warp_api_start();  // (the player followed and the game's items given: hle/warp.c, pla_npc.c)
    uint64_t now = ms_now();
    if (job) {
        char out[1100];
        int r = pla_script_result(job, out, sizeof out);
        if (r == 0) return;  // (not run yet: a menu is up, the field script waits)
        job = 0;
        if (r != 1) return;
        pthread_mutex_lock(&g_lock);
        for (int i = 0; i < g_nq; i++) {  // (not listed: not under way - 0 or 255, unless it was asked about)
            int v = 0;
            char k[48];
            snprintf(k, sizeof k, "%s=", g_q[i].id);
            const char *p = out;
            while ((p = strstr(p, k)) && p != out && p[-1] != ';') p++;
            if (p) v = atoi(p + strlen(k));
            else if (g_q[i].watch || g_q[i].probe) continue;  // (asked about but not answered: kept)
            else if (g_q[i].value >= 1 && g_q[i].value < 255) {  // (under way, now off the list: done (255) or taken back -
                g_q[i].probe = 1;                                 //  its value asked for next time)
                continue;
            }
            if (p) g_q[i].probe = 0;
            if (g_q[i].value >= 0 && v != g_q[i].value && !(g_q[i].value == 255 && v == 0)) g_q[i].changed = now;
            if (g_q[i].value >= 1 && v > g_q[i].value) moved_push(g_q[i].id, g_q[i].value, v);  // (a step done; 255 completed)
            if (!(v == 0 && g_q[i].value == 255)) g_q[i].value = v;
            g_q[i].seen = now;
        }
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (now - asked < 2000) return;
    asked = now;
    static char code[16384];
    size_t k = (size_t)snprintf(code, sizeof code, "local l = " QL " local r = {} for _, n in ipairs({");
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_nq && k < sizeof code - 200; i++) k += (size_t)snprintf(code + k, sizeof code - k, "\"%s\",", g_q[i].id);
    k += (size_t)snprintf(code + k, sizeof code - k, "}) do local v = l:GetProgress(FnvHash64.new(n)) if (v > 0 and v < 255) or ({");
    for (int i = 0; i < g_nq && k < sizeof code - 100; i++)
        if (g_q[i].watch || g_q[i].probe) k += (size_t)snprintf(code + k, sizeof code - k, "[\"%s\"]=1,", g_q[i].id);
    pthread_mutex_unlock(&g_lock);
    snprintf(code + k, sizeof code - k, "})[n] then r[#r + 1] = n .. \"=\" .. v end end return table.concat(r, \";\")");
    job = pla_script(code);
}

int missions_current(MissionNow *out) {
    pthread_once(&g_once, load);
    pthread_mutex_lock(&g_lock);
    Quest *best = NULL;
    for (int i = 0; i < g_nq; i++) {
        Quest *q = &g_q[i];
        if (q->value >= 10 && q->value < 255 && q->changed && (!best || q->changed > best->changed)) best = q;
    }
    for (int i = g_nq - 1; i >= 0 && !best; i--)  // (the story's: the latest main request under way)
        if (!strcmp(g_q[i].cat, "main") && g_q[i].value >= 10 && g_q[i].value < 255) best = &g_q[i];
    for (int i = 0; i < g_nq && !best; i++)
        if (g_q[i].value >= 10 && g_q[i].value < 255) best = &g_q[i];
    Quest q;
    if (best) q = *best;
    pthread_mutex_unlock(&g_lock);
    if (!best) return 0;
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%s", q.id);
    out->stage = q.value;
    const MtRow *r = mt_find(q.id, q.value);
    if (r && r->have_xyz) {
        memcpy(out->xyz, r->xyz, 12), out->have_xyz = 1;
        const char *a = strstr(r->map, "area");  // (its area as the world packets name it: FNV-1a 32 of "areaNN")
        if (a && strlen(a) >= 6) {
            uint32_t t = 2166136261u;
            for (int i = 0; i < 6; i++) t = (t ^ (uint8_t)a[i]) * 16777619u;
            snprintf(out->map, sizeof out->map, "#%08x", t);
        }
    }
    return 1;
}

int missions_stage(const char *id) {
    pthread_once(&g_once, load);
    pthread_mutex_lock(&g_lock);
    Quest *q = quest(id);
    int v = -1;
    if (q) {
        q->watch = 1;  // (asked about: its value comes back whatever it is)
        if (q->seen) v = q->value;
    }
    pthread_mutex_unlock(&g_lock);
    return v;
}

int missions_set_stage(const char *id, int stage) {
    pthread_once(&g_once, load);
    if (!quest(id) || stage < 1 || stage > 255) return 0;
    char code[400];
    snprintf(code, sizeof code, "local l = " QL " local was = l:GetProgress(FnvHash64.new(\"%s\")) "
                                "l:SetProgress(FnvHash64.new(\"%s\"), %d) return was", id, id, stage);
    int job = pla_script(code);
    LOG("[team] %s: progress -> %d (asked of the game's Lua, job %d)\n", id, stage, job);
    pthread_mutex_lock(&g_lock);
    Quest *q = quest(id);
    if (q) {
        if (q->value >= 1 && stage > q->value) moved_push(q->id, q->value, stage);  // (as the poll would have seen it)
        q->value = stage, q->changed = ms_now();
    }
    pthread_mutex_unlock(&g_lock);
    return job != 0;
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
            char code[96];
            snprintf(code, sizeof code, "Global.GetSaveSystem():Misc():AddGold(%d) return 1", a);
            pla_script(code);
            LOG("[team] reward: %d money\n", a);
        } else if (sscanf(t, "item:%dx%d", &a, &n) >= 1 && a > 0 && n > 0 && n < 1000) {
            pla_item_give(a, n);
            LOG("[team] reward: item %d x%d\n", a, n);
        }
    }
}

typedef struct { uint8_t *dat, *tbl; size_t dn, tn; } Msg;
static Msg g_msg[2];
static pthread_once_t g_msg_once = PTHREAD_ONCE_INIT;
static void msg_load(void) {
    static const char *names[2] = {"questlist_main", "questlist_sub"};
    for (int i = 0; i < 2; i++) {
        char p[160];
        snprintf(p, sizeof p, "bin/message/English/common/%s.dat", names[i]);
        g_msg[i].dat = romfs_read_all(p, &g_msg[i].dn);
        snprintf(p, sizeof p, "bin/message/English/common/%s.tbl", names[i]);
        g_msg[i].tbl = romfs_read_all(p, &g_msg[i].tn);
    }
    LOG("[team] the request list's words: %s\n", g_msg[0].dat && g_msg[1].dat ? "read" : "not found");
}
static bool words(const char *hexhash, char *out, size_t n) {
    if (!hexhash[0]) return false;
    pthread_once(&g_msg_once, msg_load);
    uint64_t h = strtoull(hexhash, NULL, 16);
    for (int i = 0; i < 2; i++)
        if (msg_line(g_msg[i].dat, g_msg[i].dn, g_msg[i].tbl, g_msg[i].tn, h, out, n)) return true;
    return false;
}
int missions_text(const char *id, int stage, char *title, size_t tn, char *text, size_t xn) {
    pthread_once(&g_once, load);
    const MtRow *r = mt_find(id, stage), *r0 = mt_find(id, -1);
    bool a = r0 && words(r0->title, title, tn), b = r && words(r->objective, text, xn);
    if (!a) snprintf(title, tn, "%s %s", !strncmp(id, "sub_", 4) ? "Request" : "Mission", id);
    if (!b) {
        int k = r ? r->kind : 0;
        snprintf(text, xn, "%s", k == 'D' ? "Win the battle at the marker" : k == 'C' ? "Catch the Pokemon at the marker"
                                 : k == 'R' ? "Go to the marker" : k == 'G' ? "Find it at the marker" : k == 'T' ? "Talk to them at the marker"
                                                                                                         : "Follow the marker");
    }
    return a || b;
}

int missions_where(char *map, size_t n, float xyz[3]) {
    uint32_t t = pla_npc_area_tag();
    if (t) snprintf(map, n, "#%08x", t);
    else if (n) map[0] = 0;
    return warp_player_now(xyz, NULL) ? 1 : 0;
}
