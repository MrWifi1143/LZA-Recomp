// Teams on an online server (2026-12-06): up to 4 players of the same game, made / joined in the game with a 6-letter
// code (the overlay's Team panel: ui/menu.mm). The server keeps the team (contrib/lzaserver 'T'); the relay plugin
// carries it (contrib/steamrelay larecomp_team_*); hle/team.c shares the leader's mission with the teammates (the
// "Sharing" line and marker, rewards for helping, a teammate's own mission moved on at the same stage of an action step).
// Same files in both games; the game-specific part is each game's missions file (hle/za_missions.c, hle/pla_missions.c).
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The team as the server says (the relay plugin's larecomp_team_get fills this: keep the layout as it is)
typedef struct {
    char code[7];       // ("" in none)
    int n;              // members (0: in no team)
    uint64_t id[4];     // their ids on the server (ours: larecomp_team_self)
    int lead[4];        // 1: leads (the first)
    char name[4][32];   // their account names ("player-xxxx" on a server without accounts)
} TeamView;

// ---- the overlay (ui/menu.mm)
int team_ui_available(void);  // 1: on a server with teams (the relay plugin has them)
int team_ui_get(TeamView *out, uint64_t *self);  // members (0 in none)
void team_ui_make(void);
void team_ui_join(const char *code6);
void team_ui_leave(void);
void team_ui_lead(uint64_t id);
const char *team_ui_error(void);  // the last error's words ("" none) - cleared when read
// The shared mission line for the HUD: 1 there is one (tag "SHARING", title = whose and which mission, text = its
// objective now, own = how it stands for us: "" / "Same step - yours moves on too" / "Rewards when it's done")
int team_hud(char *title, size_t tn, char *text, size_t xn, char *own, size_t on);

// ---- each game's missions (hle/za_missions.c, hle/pla_missions.c)
typedef struct {
    char id[40];     // Z-A quest id ("sub_0003"), Arceus request name ("sub_012")
    int stage;       // its stage value now (10..254; 255 done)
    char map[32];    // where its marker is (Z-A level "t1", Arceus area "ha_area00"; "" unknown)
    float xyz[3];
    int have_xyz;
} MissionNow;
int missions_current(MissionNow *out);              // 1: our current mission (the guided one, else our latest)
int missions_stage(const char *id);                 // our own stage of that mission (0 not started, 255 done, -1 unknown)
int missions_set_stage(const char *id, int stage);  // ours moved on (1 asked)
int missions_step_kind(const char *id, int stage, int *share);  // 'D'efeat 'C'atch 'R'each 'G' collect 'T'alk 'S'cene 0 unknown
void missions_give_rewards(const char *id);         // the mission's rewards (items, money) to us
int missions_text(const char *id, int stage, char *title, size_t tn, char *text, size_t xn);  // 1 words found
int missions_where(char *map, size_t n, float xyz[3]);  // our player: the level / area and position (1 known)
void missions_frame(void);                          // (a few times a second: polls, queued work)
// One of our missions that moved on since it was last asked (any mission, not only the current one: the leader may finish
// a side mission it took before this session while the story's is the one shown) - 1: its id, from -> to (255 done)
int missions_moved(char *id, size_t n, int *from, int *to);

#ifdef __cplusplus
}
#endif
