// The missions' step table for teams (hle/team.c): one row per (mission, stage) - made from the game's own data by
// tools/missions/gen_tables.py (Legends Studio's CLI) and built in (hle/za_missions_table.inc, hle/pla_missions_table.inc):
// ids, stage values, the step's kind (an action - DEFEAT / CATCH / REACH / COLLECT - or TALK / CUTSCENE / OTHER), whether
// a teammate's own mission may move on with it (share), label names / hashes, marker places and rewards. No game text:
// the words come from the player's own game files (hle/msgfile.c). Tab-separated with a header line naming the
// columns; '#' lines are comments. Same file in both games.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "missiontable.h"

static MtRow *g_rows;
static int g_n;
static char *g_text;

static int col_of(char **h, int nh, const char *name) {
    for (int i = 0; i < nh; i++)
        if (!strcmp(h[i], name)) return i;
    return -1;
}
static int split(char *line, char **f, int max) {
    int n = 0;
    f[n++] = line;
    for (char *p = line; *p && n < max; p++)
        if (*p == '\t') *p = 0, f[n++] = p + 1;
    return n;
}
static void cpy(char *d, size_t n, const char *s) {
    size_t l = strlen(s);
    if (l >= n) l = n - 1;
    memcpy(d, s, l), d[l] = 0;
    if (!strcmp(d, "-")) d[0] = 0;
}

int mt_load(const char *tsv) {
    if (g_rows) return g_n;
    g_text = strdup(tsv);
    if (!g_text) return 0;
    int cap = 1;
    for (const char *p = tsv; *p; p++) cap += *p == '\n';
    g_rows = calloc((size_t)cap, sizeof *g_rows);
    if (!g_rows) return 0;
    char *hdr[32];
    int nh = 0;
    int c_id = -1, c_work, c_cat, c_stage, c_next, c_kind, c_share, c_obj, c_title, c_map, c_target, c_x, c_y, c_z, c_rew;
    c_work = c_cat = c_stage = c_next = c_kind = c_share = c_obj = c_title = c_map = c_target = c_x = c_y = c_z = c_rew = -1;
    for (char *line = strtok(g_text, "\n"); line; line = strtok(NULL, "\n")) {
        size_t ll = strlen(line);
        if (ll && line[ll - 1] == '\r') line[ll - 1] = 0;
        if (!line[0] || line[0] == '#') continue;
        char *f[32];
        if (c_id < 0) {  // (the header)
            nh = split(line, hdr, 32);
            c_id = col_of(hdr, nh, "quest_id") >= 0 ? col_of(hdr, nh, "quest_id") : col_of(hdr, nh, "name");
            c_work = col_of(hdr, nh, "work"), c_cat = col_of(hdr, nh, "category"), c_stage = col_of(hdr, nh, "stage");
            c_next = col_of(hdr, nh, "next"), c_kind = col_of(hdr, nh, "kind"), c_share = col_of(hdr, nh, "share");
            c_obj = col_of(hdr, nh, "purpose_label") >= 0 ? col_of(hdr, nh, "purpose_label") : col_of(hdr, nh, "objective_hash");
            c_title = col_of(hdr, nh, "title_label") >= 0 ? col_of(hdr, nh, "title_label") : col_of(hdr, nh, "title_hash");
            c_map = col_of(hdr, nh, "marker_map") >= 0 ? col_of(hdr, nh, "marker_map") : col_of(hdr, nh, "area");
            c_target = col_of(hdr, nh, "marker_target") >= 0 ? col_of(hdr, nh, "marker_target") : col_of(hdr, nh, "target");
            c_x = col_of(hdr, nh, "x"), c_y = col_of(hdr, nh, "y"), c_z = col_of(hdr, nh, "z"), c_rew = col_of(hdr, nh, "rewards");
            if (c_id < 0 || c_stage < 0) return 0;
            continue;
        }
        int n = split(line, f, 32);
        if (n <= c_id || n <= c_stage) continue;
        MtRow *r = &g_rows[g_n];
        cpy(r->id, sizeof r->id, f[c_id]);
        if (c_work >= 0 && c_work < n) cpy(r->work, sizeof r->work, f[c_work]);
        if (c_cat >= 0 && c_cat < n) cpy(r->cat, sizeof r->cat, f[c_cat]);
        r->stage = atoi(f[c_stage]);
        r->next = c_next >= 0 && c_next < n ? atoi(f[c_next]) : 0;
        const char *k = c_kind >= 0 && c_kind < n ? f[c_kind] : "";
        r->kind = !strcmp(k, "DEFEAT") ? 'D' : !strcmp(k, "CATCH") ? 'C' : !strcmp(k, "REACH") ? 'R' : !strcmp(k, "COLLECT") ? 'G'
                : !strcmp(k, "TALK") ? 'T' : !strcmp(k, "CUTSCENE") ? 'S' : 'O';
        r->share = c_share >= 0 && c_share < n && atoi(f[c_share]) == 1;
        if (c_obj >= 0 && c_obj < n) cpy(r->objective, sizeof r->objective, f[c_obj]);
        if (c_title >= 0 && c_title < n) cpy(r->title, sizeof r->title, f[c_title]);
        if (c_map >= 0 && c_map < n) cpy(r->map, sizeof r->map, f[c_map]);
        if (c_target >= 0 && c_target < n) cpy(r->target, sizeof r->target, f[c_target]);
        r->have_xyz = c_x >= 0 && c_z < n && c_y < n && strcmp(f[c_x], "-") && f[c_x][0];
        if (r->have_xyz) r->xyz[0] = (float)atof(f[c_x]), r->xyz[1] = (float)atof(f[c_y]), r->xyz[2] = (float)atof(f[c_z]);
        if (c_rew >= 0 && c_rew < n) cpy(r->rewards, sizeof r->rewards, f[c_rew]);
        g_n++;
    }
    return g_n;
}
int mt_count(void) { return g_n; }
const MtRow *mt_row(int i) { return i >= 0 && i < g_n ? &g_rows[i] : NULL; }
const MtRow *mt_find(const char *id, int stage) {  // (stage -1: its first row)
    for (int i = 0; i < g_n; i++)
        if (!strcmp(g_rows[i].id, id) && (stage < 0 || g_rows[i].stage == stage)) return &g_rows[i];
    return NULL;
}
const char *mt_rewards(const char *id) {  // (on its last stage's row)
    const char *r = "";
    for (int i = 0; i < g_n; i++)
        if (!strcmp(g_rows[i].id, id) && g_rows[i].rewards[0]) r = g_rows[i].rewards;
    return r;
}
