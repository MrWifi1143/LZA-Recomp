// The missions' step table for teams (hle/missiontable.c)
#pragma once
#include <stdint.h>

typedef struct {
    char id[40], work[48], cat[8];
    int stage, next;
    int kind;   // 'D'efeat 'C'atch 'R'each 'G' collect 'T'alk 'S' cutscene 'O'ther
    int share;  // 1: a teammate's own mission at this stage may move on with the leader's
    char objective[64], title[64];  // label names (Z-A) or label hashes as 16 hex digits (Arceus)
    char map[32], target[64];
    float xyz[3];
    int have_xyz;
    char rewards[96];  // "money:4000;item:28x2" (on the last stage's row)
} MtRow;

int mt_load(const char *tsv);  // rows (once)
int mt_count(void);
const MtRow *mt_row(int i);
const MtRow *mt_find(const char *id, int stage);
const char *mt_rewards(const char *id);
