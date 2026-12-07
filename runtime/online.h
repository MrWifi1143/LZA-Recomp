// The online server's mode for the game (runtime/online.c): link or world, decided by the server's owner
#pragma once
#include <stdint.h>

typedef struct {
    int mode;        // 0 link, 1 world, -1 not known
    unsigned flags;  // 1 accounts required, 2 accounts (save sync), 4 sign-ups open, 8 teams
    uint32_t tod;    // the world's time of day now, in game seconds (0..86399); 0xffffffff none
    char name[48];   // the server's name
} OnlineInfo;

// 1 heard from the server this run, 2 only the mode last heard from it (an earlier run), 0 nothing (no relay plugin, no
// server, or it hasn't answered). wait_ms: up to that long for its first answer.
int online_server_info(OnlineInfo *out, int wait_ms);
// 1: the server in use is a world server (heard, or last time)
int online_world_mode(int wait_ms);
