// Shared world (Legends: Arceus 1.1.1; research, LARECOMP_WORLD=1): the other players of an online server
// (contrib/lzaserver, the relay plugin's shared-world channel larecomp_world_*) shown in the field.
//
// Each of the nearest SHOW players within OWN_RANGE gets a person of our own, made by the game (hle/pla_npc.c: a copy
// of one of the level's placements, its character the survey corps senior of that player's gender - the default player
// look) and walked by the game's own navigation to where they are drawn: a little in their past, between the two
// heard positions around that moment (the drawn delay follows the packets' lateness, 60..400 ms), walking or running by
// their speed. A player who leaves or goes far: their person walks off and is kept for the next one of that look.
//
// Fallback (a level without placements to copy, or before ours is up): a townsperson standing near borrowed for the
// nearest such player, as the first prototype did: Arceus places a character's drawn model from its body object
// (vtable 0x7004187048: +0x60 axes, +0x90 position) when it poses its skeleton (0x7002a6ba60(sk); drawn matrix at
// sk+0x410/+0x440), so that body is moved there before each pose and its matrix after (body found by a heap scan).
// The player: the skeleton posed where the player's body is (warp.c's warp_player_pos); its facing = the body's z axis.
//
// Packets (through the server to the same game's world members): 'P' '2' u16 seq, u32 sender ms, f32 x y z yaw speed,
// u8 body (0 p1, 1 p2), u32 area tag (hle/pla_npc.c pla_npc_area_tag: another area's players aren't shown; 0 / a 29 B
// packet without it: not known) - 33 B on a 50 ms beat while we have a body. 'O' '1' u8 body, u16 slots, an u64 dress-up item hash per
// slot worn (the save's 12 slots; hle/pla_npc.c) - our outfit, on change and every 3 s; kept per player for their person. LARECOMP_GHOST_SELF=<m>: a single-copy test - the
// "other player" is ourselves, <m> metres ahead (LARECOMP_GHOST_GENDER=0|1 its look; nothing sent or heard).
#include "../online.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../settings.h"

void rt_register_fnhook_at(uint64_t addr, int (*fn)(Cpu *c, uint64_t addr));
void rt_call_original(Cpu *c, uint64_t addr);
bool warp_player_pos(float out[3]);
uint64_t warp_player_body(void);
void *plugins_symbol(const char *name);

#define POSE_FN 0x7002a6ba60ull
#define SK_WORLD 0x410

static int g_on = -1;
static float g_self_ahead;  // (LARECOMP_GHOST_SELF)
static volatile uint64_t g_frame;

// skeletons posed lately (by pointer hash): the stand-in is picked among them
#define NSK 1024
static struct { volatile uint64_t sk; volatile float p[3]; volatile uint64_t frame, first; volatile uint32_t bones; } g_sk[NSK];
static __thread uint64_t t_posing;  // (the skeleton being posed on this thread)
static __thread uint32_t t_bones;   // (the most bones one skinning of it had: a person's body has 74 - the props' few)
static volatile uint64_t g_player_sk;
static volatile float g_me[4];  // our position and facing (radians, from the player's skeleton)
static volatile uint64_t g_me_frame;

static volatile uint64_t g_standin;
static volatile float g_draw[4];  // where the stand-in is drawn (smoothed toward the heard position)
static volatile int g_show;

static struct { uint64_t id; float tgt[4]; uint64_t heard_ns; uint16_t seq; int have; unsigned n; } g_peer;

static bool in_heap(uint64_t a) { return a >= HEAP_BASE && a < HEAP_BASE + HEAP_MAX; }

// the stand-in's body object (BODY_VTABLE): the posing places the model from it (+0x60 axes, +0x90 position), so it is
// moved there before each pose; what it was is put back when the stand-in is let go
#define BODY_VTABLE 0x7004187048ull
static volatile uint64_t g_body;
static float g_body_was[16], g_body_off[3];  // (its matrix when taken; skeleton minus body position)

static void put(float *m, const float *at, float yaw) {  // (axes turned to yaw about y, keeping their lengths; position)
    float sx = sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]), sy = sqrtf(m[4] * m[4] + m[5] * m[5] + m[6] * m[6]),
          sz = sqrtf(m[8] * m[8] + m[9] * m[9] + m[10] * m[10]);
    float cy = cosf(yaw), sn = sinf(yaw);
    m[0] = cy * sx, m[1] = 0, m[2] = -sn * sx;
    m[4] = 0, m[5] = sy, m[6] = 0;
    m[8] = sn * sz, m[9] = 0, m[10] = cy * sz;
    m[12] = at[0], m[13] = at[1], m[14] = at[2];
}

static unsigned sk_slot(uint64_t sk, uint64_t f) {  // (its entry, or a free / stale one for it)
    unsigned h = (unsigned)((sk * 0x9E3779B97F4A7C15ull) >> 54), free_at = NSK;
    for (unsigned k = 0; k < 16; k++) {
        unsigned i = (h + k) % NSK;
        if (g_sk[i].sk == sk) return i;
        if (free_at == NSK && (!g_sk[i].sk || f - g_sk[i].frame > 120)) free_at = i;
    }
    return free_at < NSK ? free_at : h;
}

// our people whose navigator doesn't walk them (a person the game made but left standing): drawn where their player
// is from their body object, as the borrowed stand-in is (no walking animation then)
#define NOV 8
typedef struct { volatile uint64_t sk, body; float was[16], off[3]; volatile float draw[4]; volatile int on, hidden; } Over;
static Over g_ov[NOV];
static int g_ov_own[NOV];  // (the person of hle/pla_npc.c it belongs to)

static int pose_hook(Cpu *c, uint64_t addr) {
    uint64_t sk = c->x[0], body = g_body;
    bool mine = sk == g_standin && g_show && in_heap(sk);
    Over *ov = NULL;
    for (int i = 0; i < NOV && !mine; i++)
        if (g_ov[i].on && g_ov[i].sk == sk) ov = &g_ov[i];
    if (ov) {
        float d[4] = {ov->draw[0], ov->draw[1], ov->draw[2], ov->draw[3]};
        uint64_t b = ov->body;
        if (b && *(const uint64_t *)(uintptr_t)b == BODY_VTABLE) {
            float at[3] = {d[0] - ov->off[0], d[1] - ov->off[1], d[2] - ov->off[2]};
            put((float *)(uintptr_t)(b + 0x60), at, d[3]);
        }
        t_posing = sk, t_bones = 0;
        rt_call_original(c, addr);
        t_posing = 0;
        put((float *)(uintptr_t)(sk + SK_WORLD), d, d[3]);
        return 1;
    }
    if (mine && body && *(const uint64_t *)(uintptr_t)body == BODY_VTABLE) {
        float at[3] = {g_draw[0] - g_body_off[0], g_draw[1] - g_body_off[1], g_draw[2] - g_body_off[2]};
        put((float *)(uintptr_t)(body + 0x60), at, g_draw[3]);
    }
    t_posing = sk, t_bones = 0;
    rt_call_original(c, addr);
    t_posing = 0;
    if (!in_heap(sk)) return 1;
    float *m = (float *)(uintptr_t)(sk + SK_WORLD);
    uint64_t f = g_frame;
    if (mine) put(m, (const float *)g_draw, g_draw[3]);
    unsigned h = sk_slot(sk, f);
    if (g_sk[h].sk != sk) g_sk[h].first = f;  // (first posed then: the mod API's characters' are new ones)
    g_sk[h].sk = sk, g_sk[h].p[0] = m[12], g_sk[h].p[1] = m[13], g_sk[h].p[2] = m[14], g_sk[h].frame = f, g_sk[h].bones = t_bones;
    float bp[3];
    // (the player's: posed where its body is - the drawn model can sit up to ~0.6 m off the body's point after a warp)
    if (t_bones >= 60 && warp_player_pos(bp) && fabsf(m[12] - bp[0]) + fabsf(m[14] - bp[2]) < 0.5f && fabsf(m[13] - bp[1]) < 1.5f) {
        g_player_sk = sk;
        // (facing: the body object's z axis - the skeleton's drawn axes don't turn with the player)
        uint64_t b = warp_player_body();
        const float *bm = b ? (const float *)(uintptr_t)(b + 0x60) : m;
        g_me[0] = m[12], g_me[1] = m[13], g_me[2] = m[14], g_me[3] = atan2f(bm[8], bm[10]), g_me_frame = f;
    }
    return 1;
}

static void let_go(void) {  // (the stand-in's body back where it was)
    uint64_t b = g_body;
    g_body = 0;
    if (b && *(const uint64_t *)(uintptr_t)b == BODY_VTABLE) memcpy((float *)(uintptr_t)(b + 0x60), g_body_was, 64);
}

// the body object of the character posed at p: a heap scan for BODY_VTABLE objects whose +0x90 is within 1 m of it
static uint64_t body_at(const float *p) {
    extern uint64_t kernel_heap_size(void), g_stdheap_used;
    uint64_t top = g_stdheap_used ? STDHEAP_BASE + g_stdheap_used : 0, heap = HEAP_BASE + kernel_heap_size();
    uint64_t hi = top > heap ? top : heap, best = 0;
    float bd = 1.0f;
    for (const uint64_t *q = (const uint64_t *)(uintptr_t)HEAP_BASE, *e = (const uint64_t *)(uintptr_t)(hi - 0xa0); q < e; q += 2) {
        if (*q != BODY_VTABLE) continue;
        const float *bp = (const float *)(q + 0x12);  // (+0x90)
        float d = fabsf(bp[0] - p[0]) + fabsf(bp[2] - p[2]);
        if (d < bd && fabsf(bp[1] - p[1]) < 2.0f) bd = d, best = (uint64_t)(uintptr_t)q;
    }
    return best;
}

// 0x70029c983c(skinning, inverse binds, bones, slots, w4 count): the palette of one skinned mesh of the skeleton posed
static int palette_hook(Cpu *c, uint64_t addr) {
    (void)addr;
    if (t_posing && (uint32_t)c->x[4] > t_bones && (uint32_t)c->x[4] < 4096) t_bones = (uint32_t)c->x[4];
    return 0;
}

static int (*w_avail)(void);
static void (*w_enable)(int);
static void (*w_send)(const void *, size_t);
static int (*w_recv)(uint64_t *, void *, size_t);

static void pick_standin(void) {
    // kept while it is still posed (we move its body, so wherever the other player goes it comes along); else the
    // person posed within 40 m of us nearest to where the other player is
    uint64_t f = g_frame, best = 0, cur = g_standin, me = g_player_sk;
    float bd = 1e30f;
    for (int i = 0; i < NSK; i++) {
        uint64_t sk = g_sk[i].sk;
        if (sk == cur && sk != me && f - g_sk[i].frame < 60) return;  // (a person right by the camera isn't posed every frame)
        if (!sk || sk == me || f - g_sk[i].frame > 3 || g_sk[i].bones < 60) continue;  // (people only)
        float dx = g_sk[i].p[0] - g_me[0], dy = g_sk[i].p[1] - g_me[1], dz = g_sk[i].p[2] - g_me[2];
        float d = sqrtf(dx * dx + dz * dz);
        if (d < 1.5f || d > 40.0f || fabsf(dy) > 8.0f) continue;
        float ex = g_sk[i].p[0] - g_peer.tgt[0], ez = g_sk[i].p[2] - g_peer.tgt[2], e = sqrtf(ex * ex + ez * ez);
        if (e < bd) bd = e, best = sk;
    }
    if (best == cur) return;
    let_go();
    g_standin = best;
    uint64_t body = 0;
    float p[3] = {0};
    for (int i = 0; best && i < NSK; i++)
        if (g_sk[i].sk == best) p[0] = g_sk[i].p[0], p[1] = g_sk[i].p[1], p[2] = g_sk[i].p[2], body = body_at(p);
    if (body) {
        memcpy(g_body_was, (const float *)(uintptr_t)(body + 0x60), 64);
        g_body_off[0] = p[0] - g_body_was[12], g_body_off[1] = p[1] - g_body_was[13], g_body_off[2] = p[2] - g_body_was[14];
        g_body = body;
    }
    LOG("[world] stand-in: skeleton %llx at %.2f %.2f %.2f, %.1f m from the other player%s, its body %llx at %.2f %.2f %.2f\n", (unsigned long long)best,
        p[0], p[1], p[2], bd, best ? "" : " (none near)", (unsigned long long)body, g_body_was[12], g_body_was[13], g_body_was[14]);
}

// ---- the other players: heard positions, drawn a little in their past, each walked by a person of our own
// (hle/pla_npc.c: made by the game, the survey corps senior of their gender, its navigator sent where they are)
#define MAXPEER 8
#define MAXMIR 64
#define NSNAP 24
#define SHOW 4            // (the nearest SHOW players within OWN_RANGE get a person)
#define OWN_RANGE 50.0f
#define ASK_RANGE 30.0f   // (a new person is asked for only this near: the game makes people far from us late, if at all)
typedef struct { uint32_t ms; float p[3], yaw, speed, ax[6]; int has_ax; } Snap;  // (ax: their ride's up and forward, riding a climber / swimmer)
typedef struct {
    uint64_t id, heard_ns, first_ns;
    int have, gender, own, n_snap, borrowed, own_up;
    uint64_t retry_ns;     // (no new person asked for before then: the last never came up)
    int ask_fail;          // (persons asked for that never came up since one did)
    float jump_at[3];      // (where they were drawn the tick before)
    uint64_t sk;           // (its person's skeleton, once seen)
    int ov;                // (its g_ov entry while drawn from its body: -1 walked by its navigator)
    uint64_t far_ns;       // (since when its person is over 2 m from where they are)
    uint64_t walk_again_ns;  // (drawn from its body: when its navigator is given it back)
    float backoff;         // (s until then: doubled each time it falls back again soon, 4..32)
    uint64_t walked_ns;    // (since when it walks again)
    float far_at[3];       // (where its person was then: one walking after them isn't stuck, only behind)
    float draw[4];
    uint64_t jump_ns;      // (their last jump over 8 m: a warp, a load - no person made for 3 s after one)
    uint16_t seq;
    Snap snap[NSNAP];      // (newest last)
    int64_t off_min;       // (min over the newest of local ms - sender ms)
    float lat[32];         // (lateness of the newest packets past that)
    int nlat;
    float behind;          // (ms drawn in their past)
    float tgt[5];          // (x y z yaw speed, drawn now)
    float tax[6];          // (their ride's up and forward then, if sent: tax_ok)
    int tax_ok;
    uint64_t order_frame;
    float ordered[3];
    unsigned heard;
    uint64_t outfit[12];   // (their dress-up items, from their 'O1' packets: worn by their person)
    int has_outfit;
    // their state ('S1': a roll, crouching, swimming, riding...: hle/pla_npc.c pla_npc_mirror) - heard values queued
    // at their moment and set on their person when it is drawn there
    struct { uint32_t ms; uint8_t k; char type; uint32_t val; } sq[128];
    int nsq;
    uint32_t st_val[MAXMIR];  // (as set on their person so far)
    char st_type[MAXMIR];
    uint32_t heard_val[MAXMIR];  // (as heard last: what changed gets queued)
    char heard_type[MAXMIR];
    int st_own;            // (the person those were set on, + 1: another gets them all again)
    int64_t draw_t;        // (the moment drawn now, in their clock)
    char name[32];         // (their account's name, from their 'N1': the walk-up trade's notes)
} Peer;
static Peer g_peers[MAXPEER];

static uint64_t now_ms(void) { return plat_now_ns() / 1000000ull; }

static void peer_take(Peer *p, uint32_t ms, const float v[4], float speed, int gender, const float *ax) {
    uint64_t now = now_ms();
    int64_t off = (int64_t)now - (int64_t)ms;
    if (!p->n_snap || off < p->off_min) p->off_min = off;
    p->lat[p->nlat++ % 32] = (float)(off - p->off_min);
    if (p->n_snap && (int32_t)(ms - p->snap[p->n_snap - 1].ms) > 1000) p->n_snap = 0, p->off_min = off;  // (a gap: menus, a load)
    if (p->n_snap == NSNAP) memmove(p->snap, p->snap + 1, sizeof(Snap) * (NSNAP - 1)), p->n_snap--;
    Snap *s = &p->snap[p->n_snap++];
    s->ms = ms, memcpy(s->p, v, 12), s->yaw = v[3], s->speed = speed, s->has_ax = ax != NULL;
    if (ax) memcpy(s->ax, ax, 24);
    p->gender = gender;
}

// where to draw them now: between the two snapshots around (now - behind) in their clock
static void peer_draw(Peer *p) {
    if (!p->n_snap) return;
    float want = 0;
    int n = p->nlat < 32 ? p->nlat : 32;
    for (int i = 0; i < n; i++) want = p->lat[i] > want ? p->lat[i] : want;
    float gap = p->n_snap > 1 ? (float)(p->snap[p->n_snap - 1].ms - p->snap[p->n_snap - 2].ms) : 70;
    want = want + 1.2f * gap + 20;
    want = want < 60 ? 60 : want > 400 ? 400 : want;
    p->behind = p->behind ? p->behind + (want - p->behind) * 0.1f : want;
    int64_t t = (int64_t)now_ms() - p->off_min - (int64_t)p->behind;
    p->draw_t = t;
    const Snap *a = &p->snap[0], *b = NULL;
    for (int i = 0; i < p->n_snap; i++) {
        if ((int64_t)p->snap[i].ms <= t) a = &p->snap[i];
        else { b = &p->snap[i]; break; }
    }
    if (!b || (int64_t)a->ms > t) {  // (before the first or past the newest: there)
        const Snap *s = b && (int64_t)a->ms > t ? a : &p->snap[p->n_snap - 1];
        memcpy(p->tgt, s->p, 12), p->tgt[3] = s->yaw, p->tgt[4] = s->speed;
        p->tax_ok = s->has_ax;
        if (s->has_ax) memcpy(p->tax, s->ax, 24);
        return;
    }
    float k = (float)(t - (int64_t)a->ms) / (float)(b->ms - a->ms ? b->ms - a->ms : 1);
    const Snap *nr = k < 0.5f ? a : b;  // (their ride's axes: the nearer one's)
    p->tax_ok = nr->has_ax;
    if (nr->has_ax) memcpy(p->tax, nr->ax, 24);
    for (int j = 0; j < 3; j++) p->tgt[j] = a->p[j] + (b->p[j] - a->p[j]) * k;
    p->tgt[3] = a->yaw + remainderf(b->yaw - a->yaw, 6.2831853f) * k, p->tgt[4] = a->speed + (b->speed - a->speed) * k;
}

// their state heard ('S1', or the single-copy test's own): what changed is queued for its moment (ms, their clock)
static void state_heard(Peer *p, uint32_t ms, int n, const uint8_t *k, const char *type, const uint32_t *val) {
    for (int j = 0; j < n; j++) {
        if (k[j] >= MAXMIR || (type[j] != 'F' && type[j] != 'I' && type[j] != 'B' && type[j] != 'T')) continue;
        if (p->heard_type[k[j]] == type[j] && p->heard_val[k[j]] == val[j]) continue;
        p->heard_type[k[j]] = type[j], p->heard_val[k[j]] = val[j];
        if (p->nsq == 128) memmove(p->sq, p->sq + 1, sizeof p->sq[0] * 127), p->nsq--;
        p->sq[p->nsq].ms = ms, p->sq[p->nsq].k = k[j], p->sq[p->nsq].type = type[j], p->sq[p->nsq].val = val[j], p->nsq++;
    }
}
// ... and set on their person once drawn at that moment (a trigger fires when its count moves on). A new person gets
// the values at once (the triggers' counts so far only noted).
static void state_apply(Peer *p) {
    extern void pla_npc_mirror(int, int, char, uint32_t);
    extern const char *pla_npc_mirror_name(int);
    if (p->st_own != p->own + 1) {
        p->st_own = p->own + 1;
        for (int k = 0; k < MAXMIR; k++) {
            p->st_type[k] = p->heard_type[k], p->st_val[k] = p->heard_val[k];
            if (p->heard_type[k] && p->heard_type[k] != 'T' && p->heard_val[k]) pla_npc_mirror(p->own, k, p->heard_type[k], p->heard_val[k]);
        }
        p->nsq = 0;
        return;
    }
    int j = 0;
    for (; j < p->nsq && (int64_t)p->sq[j].ms <= p->draw_t; j++) {
        int k = p->sq[j].k;
        char t = p->sq[j].type;
        uint32_t v = p->sq[j].val;
        bool fire = p->st_type[k] != t || p->st_val[k] != v;
        p->st_type[k] = t, p->st_val[k] = v;
        if (!fire) continue;
        pla_npc_mirror(p->own, k, t, v);
        static int nl;
        if (nl++ < 200) LOG("[world] player %016llx: %s %c %u on their person %d\n", (unsigned long long)p->id, pla_npc_mirror_name(k), t, v, p->own);
    }
    if (j) memmove(p->sq, p->sq + j, sizeof p->sq[0] * (p->nsq - j)), p->nsq -= j;
}

static void peer_let_go(Peer *p, const char *why) {
    if (p->own >= 0) {
        extern void pla_npc_order(int, const float *, int);
        extern void pla_npc_free(int);
        // (it walks off away from us, the way they were, and is kept for whoever comes next)
        float dx = p->tgt[0] - g_me[0], dz = p->tgt[2] - g_me[2], d = sqrtf(dx * dx + dz * dz);
        float to[3] = {p->tgt[0] + (d > 0.1f ? dx / d : 1) * 10, p->tgt[1], p->tgt[2] + (d > 0.1f ? dz / d : 0) * 10};
        pla_npc_order(p->own, to, 0);
        pla_npc_free(p->own);
        if (p->ov >= 0) g_ov[p->ov].draw[1] = -1000, g_ov[p->ov].hidden = 1;  // (drawn from its body: put out of sight instead)
        LOG("[world] player %016llx %s: its person walks off\n", (unsigned long long)p->id, why);
    }
    p->own = -1, p->own_up = 0, p->ov = -1, p->sk = 0, p->far_ns = 0;
}

// ---- The walk-up trade (as Z-A's, runtime/hle/warp.c there): Talk to another player's person asks them to trade; them
// doing the same by ours answers. Both games then open the trading post's own Link Trade - what Simona's script
// (bin/haxe/release/event/commutradeevent.blua, "I want to trade Pokemon") calls: AppCommand.NetTradeCall =
// UIResidentManager:StartMenuEvent(20), run here in the game's own Lua (hle/pla_script.c) - then "Someone nearby",
// the note after it, and its Link Code entry answered once with the trade's code (runtime/ui/menu.mm g_kbd_auto_once;
// the relay plugin takes the code as the server's lobby): from there the game's own trade, its saving and evolutions.
// Who is in front of us: the game's own talk query (hle/pla_npc.c pla_npc_world_talk_on) asks about their person each
// frame it is the one the player would talk to - only in the field and free (not in a menu, an event, a battle; riding:
// below, never). Then a corner note says what A does ("A: trade with <their name>") and A is kept from the game
// (g_input_swallow, runtime/hle/input.c) and taken as the trade's. The game's own "A <name>" prompt isn't used: over our
// dressed person it showed the copied placement's name, metres off (research LARECOMP_TRADE_PROMPT=1).
// The trading post must be open in our save (work WSYS_FACILITY_OPEN_COMMU, as Simona's offer): else "later in the story".
// Packets: 'T' '1' u8 kind (3 asked, 4 answered, 9 the link's state - Z-A's types), u8 state, u32 Link Code, u64 to
// (16 B); 'N' '1' u8 n, our name's n bytes (the account's) - for the note, on change and every 5 s.
void input_macro(const char *lines);
bool input_macro_busy(void);
uint64_t input_buttons_now(void);
extern volatile uint64_t g_input_swallow;
#define BTN_A_BIT 1ull
void menu_notice_for(const char *text, unsigned ms);
extern char g_kbd_auto_once[32];
int pla_script(const char *code);
int pla_script_result(int id, char *out, int cap);
int warp_work(const char *name, int set, int64_t value, int64_t *out);
bool acct_signed_in(char *name, size_t n);
uint64_t world_self_id(void);
int ldn_trade_state(void);  // (1 our room open, 2 someone joined it, 4 we joined a room, 8 the game is in Link Play)
void ldn_trade_role(int role, unsigned secs);
void ldn_trade_partner(int up);
uint64_t ldn_trade_active_ns(void);
#define TRADE_LINK_S 75
static int g_trade;            // 0 nothing, 1 we asked, 2 they asked
static uint64_t g_trade_with;  // (that player)
static uint32_t g_trade_code;
static uint64_t g_trade_at;    // (ns)
static uint64_t g_trade_ask_ns;  // (when our ask last went out)
static volatile int g_talk_req;  // (their person's index + 1: A on it - the game thread's, taken on the world tick)
static volatile int g_target_own = -1;  // (the person the game's Talk prompt is on now, and since when)
static volatile uint64_t g_target_ns;
static volatile int g_trade_test;  // (research <live>/npc "tradetest <code>": the trade's start alone, one copy)

// (a trade's own note: the corner hint below waits while it shows - up to 4 s - instead of painting over it)
static uint64_t g_note_until;
static void trade_note(const char *text, unsigned ms) {
    menu_notice_for(text, ms);
    g_note_until = plat_now_ns() + (uint64_t)(ms < 4000 ? ms : 4000) * 1000000ull;
}
static void trade_pkt(uint8_t kind, uint8_t state, uint64_t to, uint32_t code) {
    if (!w_send || !w_avail || !w_avail()) return;
    uint8_t b[16] = {'T', '1', kind, state};
    memcpy(b + 4, &code, 4), memcpy(b + 8, &to, 8);
    w_send(b, 16);
}
// (an ask or an answer goes out three times: at once, 0.5 s and 1.5 s later; the asker asks again every 2 s until the
// trade starts, the answerer answers such a repeat again, its word that its room is up starts the asker too - Z-A's)
static struct { uint8_t kind; uint64_t to; uint32_t code; uint64_t due; } g_tq[8];
static int g_tqn;
static void trade_send_one(int accept, uint64_t to, uint32_t code) {
    trade_pkt(accept ? 4 : 3, 0, to, code);
    if (!accept) g_trade_ask_ns = plat_now_ns();
}
static void trade_send(int accept, uint64_t to, uint32_t code) {
    trade_send_one(accept, to, code);
    static const unsigned later_ms[2] = {500, 1500};
    uint64_t now = plat_now_ns();
    for (int i = 0; i < 2; i++) {
        if (g_tqn == 8) memmove(g_tq, g_tq + 1, 7 * sizeof g_tq[0]), g_tqn = 7;  // (full: the oldest goes)
        g_tq[g_tqn].kind = accept ? 4 : 3, g_tq[g_tqn].to = to, g_tq[g_tqn].code = code, g_tq[g_tqn++].due = now + later_ms[i] * 1000000ull;
    }
}
static void trade_send_due(uint64_t now, int drop_asks) {  // (drop_asks: we aren't asking any more - its copies stay home)
    int j = 0;
    for (int i = 0; i < g_tqn; i++) {
        if (drop_asks && g_tq[i].kind == 3) continue;
        if (g_tq[i].due <= now) trade_pkt(g_tq[i].kind, 0, g_tq[i].to, g_tq[i].code);
        else g_tq[j++] = g_tq[i];
    }
    g_tqn = j;
}
static struct { uint64_t from; uint32_t code; } g_asks_seen[8];  // (asks we had - their repeats aren't new asks)
static int g_asks_seen_pos;
static bool ask_seen(uint64_t from, uint32_t code) {
    for (int i = 0; i < 8; i++) if (g_asks_seen[i].from == from && g_asks_seen[i].code == code) return true;
    return false;
}
static void ask_note(uint64_t from, uint32_t code) {
    if (ask_seen(from, code)) return;
    g_asks_seen[g_asks_seen_pos].from = from, g_asks_seen[g_asks_seen_pos].code = code, g_asks_seen_pos = (g_asks_seen_pos + 1) % 8;
}
static Peer *peer_of(uint64_t id) {
    for (int i = 0; i < MAXPEER; i++) if (g_peers[i].have && g_peers[i].id == id) return &g_peers[i];
    return NULL;
}
static const char *peer_name(uint64_t id) {  // (their account's name, as they sent it; else "the other player")
    const Peer *p = peer_of(id);
    return p && p->name[0] ? p->name : "the other player";
}
// the trading post open in our save, as Simona offers trades (work WSYS_FACILITY_OPEN_COMMU; LARECOMP_TRADE_OPEN=1: as if)
static bool trade_open(void) {
    if (getenv("LARECOMP_TRADE_OPEN") && atoi(getenv("LARECOMP_TRADE_OPEN")) > 0) return true;
    int64_t v = 0;
    return warp_work("WSYS_FACILITY_OPEN_COMMU", 0, 0, &v) && v > 0;
}

// ---- the link (Z-A's: runtime/services/ldn.c ldn_trade_role - the answerer hosts, the asker only joins, its looks wait
// until the answerer's room is up; the answerer says so, 'T' 9 state 1). Not linked by the end of TRADE_LINK_S: both are
// told (state 3), a note says so, and the game is backed out of its search
static struct {
    int role;  // 0 none, 1 we host (we answered), 2 we join (we asked)
    uint64_t with;
    uint32_t code;
    uint64_t start_ns, linked_ns, up_sent_ns;
    int up_sent, matched, active, dropped, retries, again_presses;
    uint64_t inactive_ns, again_ns;
    int kbd_presses;   // (A's pressed into the trade's menu until its Link Code entry took the code)
    uint64_t kbd_ns;
    int script;        // (the menu's script job)
} g_tl;
// (backing the game out of a search that didn't link - Arceus: B ends the search ("Ending communication..."), back to the
// choice of who to trade with; B there leaves the menu. So: B every 3 s while the game still searches (up to 6), then B
// until the game's own word is that its menu is closed (UIResidentManager:IsMenuEventExecuting, asked in its Lua - up
// to 4); no presses past that: a B in the field crouches, an A there could talk to someone)
static struct { int stage, tries, menu_job, b_presses; uint64_t tried_ns; } g_bo;
static void trade_link_send(uint8_t state) { trade_pkt(9, state, g_tl.with, g_tl.code); }
static void trade_link_end(const char *why, bool tell, bool back_out) {
    LOG("[world] trade: %s (%s, %.1f s after it began)\n", why, g_tl.role == 1 ? "we host" : "we join",
        (double)(plat_now_ns() - g_tl.start_ns) / 1e9);
    if (tell)
        for (int i = 0; i < 3; i++) trade_link_send(3);
    ldn_trade_role(0, 0);
    g_tl.role = 0;
    if (!g_tl.matched) g_kbd_auto_once[0] = 0;  // (a Link Code still waiting for a keyboard: not for the next one the player opens)
    if (back_out) memset(&g_bo, 0, sizeof g_bo), g_bo.stage = 1, g_bo.tried_ns = plat_now_ns() - 3000000000ull;
}
static void back_out_frame(uint64_t now) {
    if (!g_bo.stage || input_macro_busy()) return;
    if (!g_bo.tried_ns) g_bo.tried_ns = now;
    if (now - g_bo.tried_ns < 3000000000ull) return;
    if (g_bo.stage == 1) {
        uint64_t a = ldn_trade_active_ns();
        bool searching = a && now - a < 1000000000ull && a > g_bo.tried_ns;
        if (searching && g_bo.tries < 6) {
            g_bo.tries++, g_bo.tried_ns = 0;
            input_macro("300ms -\n170ms B\n500ms -\n");
            return;
        }
        if (searching) {
            g_bo.stage = 0;
            LOG("[world] trade: couldn't stop the game's search - left to the player\n");
            return;
        }
        g_bo.stage = 2, g_bo.tried_ns = now;
        LOG("[world] trade: the game's search stopped (%d B) - out of its menu\n", g_bo.tries);
        return;
    }
    // (stage 2: is its menu still open? the answer comes once its Lua runs again - none after 3 s: taken as open)
    static const char *ask = "return tostring(UIResidentManager.__haxe_export_GetInstance():IsMenuEventExecuting())";
    if (!g_bo.menu_job) { g_bo.menu_job = pla_script(ask), g_bo.tried_ns = now; return; }
    char out[64] = "";
    int r = pla_script_result(g_bo.menu_job, out, sizeof out);
    if (r == 1 && !strcmp(out, "false")) {
        g_bo.stage = 0, g_bo.menu_job = 0;
        LOG("[world] trade: back in the field (%d B)\n", g_bo.b_presses);
        return;
    }
    if (r == 0 && now - g_bo.tried_ns < 3000000000ull) return;
    if (g_bo.b_presses >= 4) {
        g_bo.stage = 0, g_bo.menu_job = 0;
        LOG("[world] trade: its menu still open after %d B - left to the player\n", g_bo.b_presses);
        return;
    }
    g_bo.b_presses++, input_macro("170ms B\n500ms -\n");
    if (r != 0) g_bo.menu_job = pla_script(ask);  // (still waiting: the same question stands)
    g_bo.tried_ns = now;
}

static void trade_link_frame(void) {
    uint64_t now = plat_now_ns();
    int st = ldn_trade_state();
    back_out_frame(now);
    if (!g_tl.role) return;
    if (g_tl.script) {  // (the menu's start in the game's Lua: how it went)
        char out[256];
        int r = pla_script_result(g_tl.script, out, sizeof out);
        if (r) LOG("[world] trade: the game's Link Trade %s%s%s\n", r == 1 ? "opened" : "didn't open: ", r == 1 ? "" : out, ""), g_tl.script = 0;
        if (r == 2) {
            trade_note("The trade couldn't open here. Try again.", 6000);
            trade_link_end("its menu didn't open", true, false);
            return;
        }
    }
    // (the trade's menu: "Someone nearby", then the note after it - one A every 2 s until its Link Code entry has taken
    // the code: the menu can take a while to come up, and an A before it goes nowhere)
    if (g_kbd_auto_once[0] && !g_tl.matched && !(st & 8) && g_tl.kbd_presses < 8 && now - g_tl.kbd_ns >= 2000000000ull && !input_macro_busy()) {
        g_tl.kbd_ns = now, g_tl.kbd_presses++;
        input_macro("170ms A\n300ms -\n");
    }
    if (st & 8) g_tl.active = 1, g_tl.inactive_ns = 0;
    else if (g_tl.active && !g_tl.inactive_ns) g_tl.inactive_ns = now;
    if (g_tl.role == 1) {  // (our room: the other is told when it is up, again every 0.5 s, and when it closes - closed:
        int up = st & 1;    //  again every second until linked, it is our answer too, should that be lost)
        bool again = up ? now - g_tl.up_sent_ns >= 500000000ull : !g_tl.matched && now - g_tl.up_sent_ns >= 1000000000ull;
        if (up != g_tl.up_sent || again) {
            trade_link_send((uint8_t)up);
            if (up != g_tl.up_sent) LOG("[world] trade: our room is %s t %llu\n", up ? "up" : "closed", (unsigned long long)(now / 1000000));
            g_tl.up_sent = up, g_tl.up_sent_ns = now;
        }
    }
    bool linked = (st & 6) != 0;
    if (!linked && g_tl.linked_ns && !g_tl.matched) {
        g_tl.dropped = 1;
        LOG("[world] trade: the link dropped %.1f s after it was made (the game's own session over it failed)\n", (double)(now - g_tl.linked_ns) / 1e9);
    }
    if (!linked) g_tl.linked_ns = 0;
    else if (!g_tl.linked_ns) g_tl.linked_ns = now;
    if (!g_tl.matched && g_tl.linked_ns && now - g_tl.linked_ns >= 12000000000ull) {
        g_tl.matched = 1;
        LOG("[world] trade: linked with %016llx (%s) %.1f s after it began\n", (unsigned long long)g_tl.with,
            g_tl.role == 1 ? "they joined our room" : "we joined their room", (double)(g_tl.linked_ns - g_tl.start_ns) / 1e9);
    }
    // (we joined, then the game's own session over the link failed: "No one could be found", back to the choice of who
    // to trade with - the one who joins goes again: A past the message, A for Someone nearby, A past the note, the Link
    // Code answers itself; up to 3 times)
    if (g_tl.again_ns) {
        if (st & 8) {
            g_tl.again_ns = 0, g_tl.active = 1, g_tl.inactive_ns = 0;
            LOG("[world] trade: the game is looking again (%d press%s)\n", g_tl.again_presses, g_tl.again_presses == 1 ? "" : "es");
        } else if (now - g_tl.again_ns >= 3000000000ull && !input_macro_busy()) {
            if (g_tl.again_presses >= 6) {
                g_tl.again_ns = 0;
                LOG("[world] trade: the game didn't start looking again\n");
            } else {
                g_tl.again_ns = now, g_tl.again_presses++;
                snprintf(g_kbd_auto_once, sizeof g_kbd_auto_once, "%08u", g_tl.code);
                input_macro("170ms A\n300ms -\n");
            }
            return;
        } else return;
    }
    if (g_tl.role == 2 && g_tl.dropped && !g_tl.matched && g_tl.inactive_ns && now - g_tl.inactive_ns >= 1000000000ull &&
        g_tl.retries < 3 && now - g_tl.start_ns < (uint64_t)(TRADE_LINK_S - 15) * 1000000000ull && !input_macro_busy()) {
        g_tl.retries++, g_tl.dropped = 0, g_tl.again_presses = 1, g_tl.again_ns = now;
        snprintf(g_kbd_auto_once, sizeof g_kbd_auto_once, "%08u", g_tl.code);
        input_macro("170ms A\n300ms -\n");
        trade_note("The link dropped - linking up again...", 5000);
        LOG("[world] trade: linking up again (try %d)\n", g_tl.retries + 1);
        return;
    }
    if (g_tl.inactive_ns && now - g_tl.inactive_ns >= 4000000000ull) {  // (out of Link Trade: the trade is over, or it was left)
        if (g_tl.matched) trade_link_end("over", false, false);
        else trade_note("The trade search ended before you linked up.", 6000), trade_link_end("search ended before it linked", true, false);
        return;
    }
    if (!g_tl.matched && now - g_tl.start_ns >= (uint64_t)TRADE_LINK_S * 1000000000ull) {
        trade_note("Couldn't link up with the other player for the trade. Back to the field - try again.", 8000);
        trade_link_end("not linked in time", true, (st & 8) != 0);
    }
}
// (role: 1 we host - we answered; 2 we join - we asked. Both go in at once; the joiner's looks wait for the host's room)
static void trade_start(uint32_t code, int role) {
    snprintf(g_kbd_auto_once, sizeof g_kbd_auto_once, "%08u", code);
    memset(&g_tl, 0, sizeof g_tl);
    g_tl.role = role, g_tl.with = g_trade_with, g_tl.code = code, g_tl.start_ns = plat_now_ns();
    g_tl.kbd_ns = g_tl.start_ns + 500000000ull;  // (its first A 2.5 s on: the menu up)
    g_tl.script = pla_script("UIResidentManager.__haxe_export_GetInstance():__haxe_export_StartMenuEvent(20) return 'ok'");
    char t[128];
    snprintf(t, sizeof t, "Trading with %s (Link Code %04u %04u)", peer_name(g_trade_with), code / 10000, code % 10000);
    trade_note(t, 8000);
    LOG("[world] trade: Link Code %08u (%s) t %llu\n", code, role == 1 ? "we host" : "we join", (unsigned long long)(plat_now_ns() / 1000000));
    ldn_trade_role(role, TRADE_LINK_S + 30);
    g_trade = 0;
    trade_send_due(0, 1);  // (our ask's later copies: not needed now)
}
static void trade_link_message(uint64_t from, uint32_t code, uint8_t state) {  // ('T' 9)
    if (g_trade == 1 && from == g_trade_with && code == g_trade_code) {
        if (state <= 1) {  // (they host our trade - their answer itself didn't get here)
            LOG("[world] trade: their room's word came, their answer didn't - we join\n");
            trade_start(code, 2);
        } else if (state == 3) {
            g_trade = 0;
            trade_note("The other player couldn't link up or stopped. Try again.", 6000);
            LOG("[world] trade: they gave up before we heard their answer\n");
            return;
        } else if (state == 4) {
            g_trade = 0;
            char t[128];
            snprintf(t, sizeof t, "%s can't trade yet - trading opens later in their story.", peer_name(from));
            trade_note(t, 6000);
            LOG("[world] trade: they can't trade yet (their trading post isn't open)\n");
            return;
        }
    }
    if (!g_tl.role || from != g_tl.with || code != g_tl.code) return;
    if (state <= 1 && g_tl.role == 2) {
        static int was;
        ldn_trade_partner(state);
        if (state != was) LOG("[world] trade: their room is %s t %llu\n", state ? "up" : "closed", (unsigned long long)(plat_now_ns() / 1000000));
        was = state;
    } else if (state == 3 && !g_tl.matched) {
        trade_note("The other player couldn't link up or stopped. Back to the field - try again.", 8000);
        trade_link_end("they gave up", false, (ldn_trade_state() & 8) != 0);
    }
}
static void trade_message(uint64_t from, uint8_t kind, uint32_t code) {  // ('T' 3 / 4, to us)
    if (code < 10000000u || code >= 100000000u) return;  // (a Link Code has 8 digits)
    if (kind == 4) {
        if (g_trade == 1 && from == g_trade_with && code == g_trade_code) trade_start(code, 2);
        return;
    }
    if (g_tl.role && from == g_tl.with && code == g_tl.code) {  // (the trade we're in: they ask again - our answer didn't
        static uint64_t at;                                        //  get there; once a second)
        uint64_t now = plat_now_ns();
        if (g_tl.role == 1 && now - at >= 1000000000ull) {
            at = now;
            trade_send_one(1, from, code);
            LOG("[world] trade: they asked again - our answer again\n");
        }
        return;
    }
    if (g_trade == 1 && from == g_trade_with && code != g_trade_code) {  // (we asked each other at once: the lower Link Code -
        ask_note(from, code);                                             //  its asker joins)
        if (code < g_trade_code) {
            LOG("[world] trade: we asked each other - theirs (code %08u) stands, we answer it\n", code);
            g_trade_code = code;
            trade_send(1, g_trade_with, g_trade_code);
            trade_start(g_trade_code, 1);
        } else if (g_tqn == 0) {
            LOG("[world] trade: we asked each other - ours (code %08u) stands, asked again\n", g_trade_code);
            trade_send(0, g_trade_with, g_trade_code);
        }
        return;
    }
    if (g_trade == 2 && from == g_trade_with && code == g_trade_code) return;  // (a repeat)
    if (ask_seen(from, code)) return;  // (an ask we had and moved on from)
    uint64_t now = plat_now_ns();
    if (g_trade == 2 && now - g_trade_at < 10000000000ull) return;  // (a newer ask within 10 s: the first one stands)
    if (g_tl.role) return;  // (in a trade already)
    ask_note(from, code);
    char t[160];
    if (!trade_open()) {  // (our trading post isn't open yet: they're told)
        for (int i = 0; i < 2; i++) trade_pkt(9, 4, from, code);
        snprintf(t, sizeof t, "%s wants to trade, but trading opens later in your story.", peer_name(from));
        trade_note(t, 8000);
        LOG("[world] trade asked by %016llx (code %08u): our trading post isn't open yet - told them\n", (unsigned long long)from, code);
        return;
    }
    g_trade = 2, g_trade_with = from, g_trade_code = code, g_trade_at = now;
    snprintf(t, sizeof t, "%s wants to trade! Walk up to them and press A.", peer_name(from));
    trade_note(t, 8000);
    LOG("[world] trade asked by %016llx (code %08u)\n", (unsigned long long)from, code);
}
// The game thread asks (hle/pla_npc.c): their person i, in front of us now - A trades there? (and the note says so)
int pla_world_talkable(int own) {
    if (g_on <= 0 || !w_avail || !w_avail()) return 0;
    extern int pla_npc_my_riding(void);
    if (pla_npc_my_riding() || g_tl.role || g_bo.stage) return 0;
    for (int i = 0; i < MAXPEER; i++)
        if (g_peers[i].have && g_peers[i].own == own) {
            g_target_own = own, g_target_ns = plat_now_ns();
            return 1;
        }
    return 0;
}
void pla_world_talked(int own) { g_talk_req = own + 1; }
void pla_world_trade_test(uint32_t code) { g_trade_test = (int)code; }

static void trade_frame(void) {
    uint64_t now = plat_now_ns();
    if (g_trade_test) {  // (research: the trade's start alone - the menu, the code - no one to trade with)
        uint32_t c = (uint32_t)g_trade_test;
        g_trade_test = 0, g_trade_with = 0;
        LOG("[world] trade test: Link Code %08u\n", c);
        trade_start(c, 1);
    }
    trade_link_frame();
    if (g_trade && now - g_trade_at > 120000000000ull) {  // (two minutes: forgotten)
        if (g_trade == 1) trade_note("No answer to the trade request.", 4000);
        LOG("[world] trade: %s %016llx forgotten after 2 minutes\n", g_trade == 1 ? "our ask of" : "the ask of", (unsigned long long)g_trade_with);
        g_trade = 0;
    }
    trade_send_due(now, g_trade != 1);
    if (g_trade == 1 && now - g_trade_ask_ns >= 2000000000ull) trade_send_one(0, g_trade_with, g_trade_code);  // (again every
    // 2 s until they answer: a lost ask, or their answer lost)
    // (their person in front of us: the note - what A does there)
    Peer *by = NULL;
    int t = g_target_own;
    if (t >= 0 && now - g_target_ns < 250000000ull)  // (the game asks each frame while it is in front)
        for (int i = 0; i < MAXPEER && !by; i++)
            if (g_peers[i].have && g_peers[i].own == t) by = &g_peers[i];
    bool theirs = by && g_trade && by->id == g_trade_with;
    static uint64_t hint_ns;
    bool busy = input_macro_busy() || g_tl.role || g_bo.stage;
    if (by && !busy && now - hint_ns >= 500000000ull && now >= g_note_until) {
        hint_ns = now;
        char h[96];
        const char *nm = by->name[0] ? by->name : "this player";
        if (!trade_open()) snprintf(h, sizeof h, "Trading opens later in the story");
        else if (theirs && g_trade == 2) snprintf(h, sizeof h, "A: accept %s's trade", nm);
        else if (theirs && g_trade == 1) snprintf(h, sizeof h, "Trade asked: waiting for %s", by->name[0] ? nm : "them");
        else snprintf(h, sizeof h, "A: trade with %s", nm);
        menu_notice_for(h, 700);
    }
    // (A while a player's person is the one in front of us: kept from the game - it would talk to no one there, or to
    // someone behind them - and taken as the trade's; held on until let go: a long press outlasts the menu's opening)
    static bool was, eat;
    bool a = (input_buttons_now() & BTN_A_BIT) != 0, press = a && !was;
    was = a;
    if (!a) eat = false;
    g_input_swallow = (by && !busy) || eat ? BTN_A_BIT : 0;
    int req = g_talk_req;
    g_talk_req = 0;
    if (!req && by && !busy && press) req = by->own + 1, eat = true;
    if (!req) return;
    by = NULL;
    for (int i = 0; i < MAXPEER && !by; i++)
        if (g_peers[i].have && g_peers[i].own == req - 1) by = &g_peers[i];
    if (!by || busy) return;
    if (!trade_open()) {
        trade_note("Trading opens later in the story.", 4000);
        LOG("[world] trade: A by %016llx's person - our trading post isn't open yet\n", (unsigned long long)by->id);
        return;
    }
    theirs = g_trade && by->id == g_trade_with;
    if (theirs && g_trade == 2) {
        trade_send(1, g_trade_with, g_trade_code);
        trade_start(g_trade_code, 1);
    } else if (!theirs || g_trade == 0) {
        g_trade_code = 10000000u + (uint32_t)(now / 1000 % 89999999u);
        g_trade = 1, g_trade_with = by->id, g_trade_at = now;
        trade_send(0, g_trade_with, g_trade_code);
        char m[128];
        snprintf(m, sizeof m, "Trade request sent. Waiting for %s to walk up to you and press A.", by->name[0] ? by->name : "them");
        trade_note(m, 6000);
        LOG("[world] trade asked of %016llx (code %08u)\n", (unsigned long long)g_trade_with, g_trade_code);
    } else {
        trade_send(0, g_trade_with, g_trade_code);  // (again, in case it was lost)
    }
}

static float g_ghost_ax[6];
static bool g_ghost_ax_ok;
static void world_tick(uint64_t frame) {
    static bool init;
    extern int pla_npc_gender(void), pla_npc_new(const float *, int, const uint64_t *), pla_npc_state(int), pla_npc_take(int, const uint64_t *, const float *);
    extern int pla_npc_my_outfit(uint64_t *), pla_npc_outfit(int, const uint64_t *);
    extern void pla_npc_order(int, const float *, int);
    if (!init) {
        init = true;
        for (int i = 0; i < MAXPEER; i++) g_peers[i].own = -1;
        if (!g_self_ahead) {
            w_avail = (int (*)(void))plugins_symbol("larecomp_world_available");
            w_enable = (void (*)(int))plugins_symbol("larecomp_world_enable");
            w_send = (void (*)(const void *, size_t))plugins_symbol("larecomp_world_send");
            w_recv = (int (*)(uint64_t *, void *, size_t))plugins_symbol("larecomp_world_recv");
            LOG("[world] shared world: %s\n", w_avail && w_avail() ? "through the online server" : "no online server (relay plugin + online_server needed)");
        } else LOG("[world] shared world: single-copy test, ourselves %.1f m ahead\n", g_self_ahead);
        extern void pla_npc_world_talk_on(void);
        pla_npc_world_talk_on();  // (the walk-up trade's A: the game's Talk prompt over their person)
    }
    uint64_t now = plat_now_ns();
    {   // (riding: where we are is our body - the ride Pokémon's, on the ground - not our skeleton up on the saddle; our
        // way, the body's z axis)
        extern int pla_npc_my_riding(void);
        float bp[3];
        uint64_t b = warp_player_body();
        if (pla_npc_my_riding() && b && warp_player_pos(bp)) {
            const float *bm = (const float *)(uintptr_t)(b + 0x60);
            g_me[0] = bp[0], g_me[1] = bp[1], g_me[2] = bp[2], g_me[3] = atan2f(bm[8], bm[10]), g_me_frame = frame;
        }
    }
    bool me_ok = g_me_frame && frame - g_me_frame < 10;
    static uint64_t tick_ns;
    float tick_dt = tick_ns && now > tick_ns ? (float)(now - tick_ns) * 1e-9f : 0.033f;
    tick_dt = tick_dt > 0.2f ? 0.2f : tick_dt;
    tick_ns = now;
    // our speed (m/s, eased)
    static float last_me[3], my_speed;
    static uint64_t last_me_ns;
    if (me_ok) {
        float dt = last_me_ns ? (float)(now - last_me_ns) * 1e-9f : 0;
        if (dt > 0.02f) {
            float dx = g_me[0] - last_me[0], dz = g_me[2] - last_me[2], v = sqrtf(dx * dx + dz * dz) / dt;
            my_speed += ((v > 20 ? my_speed : v) - my_speed) * 0.3f;
            last_me[0] = g_me[0], last_me[1] = g_me[1], last_me[2] = g_me[2], last_me_ns = now;
        } else if (!last_me_ns) last_me[0] = g_me[0], last_me[1] = g_me[1], last_me[2] = g_me[2], last_me_ns = now;
    }
    int gender = pla_npc_gender();
    if (w_avail && w_avail()) {
        static bool enabled;
        if (!enabled) w_enable(1), enabled = true;
        static uint16_t seq;
        static uint64_t sent_ms;
        uint64_t ms = now_ms();
        if (me_ok && ms - sent_ms >= 50) {  // (on a 50 ms beat)
            sent_ms = ms;
            uint8_t b[64] = {'P', '2'};
            uint32_t m32 = (uint32_t)ms;
            float v[5] = {g_me[0], g_me[1], g_me[2], g_me[3], my_speed};
            seq++;
            memcpy(b + 2, &seq, 2), memcpy(b + 4, &m32, 4), memcpy(b + 8, v, 20);
            b[28] = gender > 0;
            extern uint32_t pla_npc_area_tag(void);
            uint32_t tag = pla_npc_area_tag();
            memcpy(b + 29, &tag, 4);
            // (riding a climber / swimmer: its up and forward axes too - on a wall it isn't upright - 57 B)
            extern int pla_npc_my_axes(float *);
            float ax[6];
            bool has_ax = pla_npc_my_axes(ax);
            if (has_ax) memcpy(b + 33, ax, 24);
            uint8_t bb[64];
            memcpy(bb, b, 33);
            if (has_ax) memcpy(bb + 33, ax, 24);
            w_send(bb, has_ax ? 57 : 33);
        }
        // our outfit (the save's 12 dress-up item slots): when it changes, and every 3 s for who joined since - 'O' '1'
        // u8 body, u16 the slots worn, an u64 item hash each (the server passes on up to 96 B: 11 slots at most)
        static uint64_t outfit_ms, sent_outfit[12];
        uint64_t mine[12];
        if (me_ok && pla_npc_my_outfit(mine) && (ms - outfit_ms >= 3000 || memcmp(mine, sent_outfit, sizeof mine))) {
            uint8_t o[96] = {'O', '1', (uint8_t)(gender > 0)};
            uint16_t mask = 0;
            int n = 5;
            for (int i = 0; i < 12 && n + 8 <= 96; i++)
                if (mine[i] && mine[i] != 0xcbf29ce484222645ull) mask |= 1 << i, memcpy(o + n, &mine[i], 8), n += 8;
            memcpy(o + 3, &mask, 2), memcpy(sent_outfit, mine, 96), outfit_ms = ms;
            w_send(o, (size_t)n);
        }
        // our state (hle/pla_npc.c pla_npc_my_state: a roll, crouching, swimming, riding...) - 'S' '1' u32 ms, u8 n, n x
        // {u8 index, u8 type F/I/B/T, u32 value (a trigger: its count)}: on each change and every 0.5 s
        {
            extern int pla_npc_my_state(uint8_t *, char *, uint32_t *, int, uint32_t *);
            static uint32_t sent_seq;
            static uint64_t st_ms;
            uint8_t ki[14];
            char kt[14];
            uint32_t kv[14], sq;
            int ns = pla_npc_my_state(ki, kt, kv, 14, &sq);
            if (me_ok && ns > 0 && (sq != sent_seq || ms - st_ms >= 500)) {
                uint8_t o[96] = {'S', '1'};
                uint32_t m32 = (uint32_t)ms;
                memcpy(o + 2, &m32, 4), o[6] = (uint8_t)ns;
                for (int i = 0; i < ns; i++) o[7 + i * 6] = ki[i], o[8 + i * 6] = (uint8_t)kt[i], memcpy(o + 9 + i * 6, &kv[i], 4);
                w_send(o, (size_t)(7 + ns * 6));
                sent_seq = sq, st_ms = ms;
            }
            // (our ride Pokémon's net parameters - hle/pla_npc.c k_rmirror - in 'S1' packets too, indices past ours: what
            // changed at once, the rest in turn every 0.5 s)
            extern int pla_npc_my_rstate(uint8_t *, char *, uint32_t *, int, int);
            static uint64_t rs_ms;
            bool full = ms - rs_ms >= 500;
            int nr = me_ok ? pla_npc_my_rstate(ki, kt, kv, 14, full) : 0;
            if (full) rs_ms = ms;
            if (nr > 0) {
                uint8_t o[96] = {'S', '1'};
                uint32_t m32 = (uint32_t)ms;
                memcpy(o + 2, &m32, 4), o[6] = (uint8_t)nr;
                for (int i = 0; i < nr; i++) o[7 + i * 6] = ki[i], o[8 + i * 6] = (uint8_t)kt[i], memcpy(o + 9 + i * 6, &kv[i], 4);
                w_send(o, (size_t)(7 + nr * 6));
            }
        }
        {   // our name (the account's), for their walk-up trade notes - 'N' '1' u8 n, the name: on change, every 5 s
            static uint64_t name_ms;
            char nm[64] = "";
            if (ms - name_ms >= 5000 && acct_signed_in(nm, sizeof nm) && nm[0]) {
                size_t l = strlen(nm) < 31 ? strlen(nm) : 31;
                uint8_t o[40] = {'N', '1', (uint8_t)l};
                memcpy(o + 3, nm, l);
                w_send(o, 3 + l);
                name_ms = ms;
            }
        }
        uint8_t b[128];
        uint64_t from;
        int n;
        while ((n = w_recv(&from, b, sizeof b)) > 0) {
            if (n > 2 && b[0] == 'L' && b[1] == '1') {  // (a script message's piece / a chat line's: hle/luanet.c)
                void luanet_heard(uint64_t from, const uint8_t *b, int n);
                luanet_heard(from, b + 2, n - 2);
                continue;
            }
            if (n >= 16 && b[0] == 'T' && b[1] == '1') {  // (the walk-up trade: asked, answered, the link's state)
                uint32_t code;
                uint64_t to;
                memcpy(&code, b + 4, 4), memcpy(&to, b + 8, 8);
                if (to != world_self_id() || !to) continue;
                // (from a player we hear, or the one we trade with - their position may come only after this)
                if (!peer_of(from) && from != g_trade_with && from != g_tl.with) continue;
                if (b[2] == 3 || b[2] == 4) trade_message(from, b[2], code);
                else if (b[2] == 9) trade_link_message(from, code, b[3]);
                continue;
            }
            if (n >= 3 && b[0] == 'N' && b[1] == '1') {  // (their name)
                Peer *p = peer_of(from);
                int l = b[2] < 31 && 3 + b[2] <= n ? b[2] : 0;
                if (!p || !l) continue;
                char nm[32];
                int k = 0;
                for (int i = 0; i < l; i++) if (b[3 + i] >= 0x20 && b[3 + i] != 0x7f) nm[k++] = (char)b[3 + i];
                nm[k] = 0;
                if (strcmp(nm, p->name)) LOG("[world] player %016llx's name heard\n", (unsigned long long)from), snprintf(p->name, sizeof p->name, "%s", nm);
                continue;
            }
            if (n >= 5 && b[0] == 'O' && b[1] == '1') {  // (an outfit: kept for when they get a person, put on theirs)
                uint64_t fit[12];
                uint16_t mask;
                memcpy(&mask, b + 3, 2);
                int k = 5;
                for (int i = 0; i < 12; i++) {
                    fit[i] = 0xcbf29ce484222645ull;
                    if ((mask >> i & 1) && k + 8 <= n) memcpy(&fit[i], b + k, 8), k += 8;
                }
                for (int i = 0; i < MAXPEER; i++) {
                    Peer *p = &g_peers[i];
                    if (!p->have || p->id != from) continue;
                    bool changed = !p->has_outfit || memcmp(p->outfit, fit, 96);
                    memcpy(p->outfit, fit, 96), p->has_outfit = 1;
                    if (changed) LOG("[world] player %016llx's outfit heard\n", (unsigned long long)from);
                    if (changed && p->own >= 0 && pla_npc_outfit(p->own, p->outfit)) peer_let_go(p, "has an outfit its person can't wear"), p->retry_ns = 0;
                }
                continue;
            }
            if (n >= 7 && b[0] == 'S' && b[1] == '1') {  // (their state: queued for when they are drawn then)
                uint32_t sm;
                memcpy(&sm, b + 2, 4);
                int ns = b[6] < 14 ? b[6] : 14;
                if (7 + ns * 6 > n) continue;
                uint8_t ki[14];
                char kt[14];
                uint32_t kv[14];
                for (int i = 0; i < ns; i++) ki[i] = b[7 + i * 6], kt[i] = (char)b[8 + i * 6], memcpy(&kv[i], b + 9 + i * 6, 4);
                for (int i = 0; i < MAXPEER; i++)
                    if (g_peers[i].have && g_peers[i].id == from) state_heard(&g_peers[i], sm, ns, ki, kt, kv);
                continue;
            }
            if (n < 29 || b[0] != 'P' || b[1] != '2') continue;
            if (n >= 33) {  // (in another area: not here - heard no more, their person goes)
                extern uint32_t pla_npc_area_tag(void);
                uint32_t tag, mine = pla_npc_area_tag();
                memcpy(&tag, b + 29, 4);
                if (tag && mine && tag != mine) continue;
            }
            float v[5];
            uint16_t s;
            uint32_t sm;
            memcpy(&s, b + 2, 2), memcpy(&sm, b + 4, 4), memcpy(v, b + 8, 20);
            bool bad = false;
            for (int j = 0; j < 5; j++) bad |= !isfinite(v[j]) || fabsf(v[j]) > 1e5f;
            if (bad || v[4] < 0 || v[4] > 100) continue;
            Peer *p = NULL, *fr = NULL;
            for (int i = 0; i < MAXPEER; i++) {
                if (g_peers[i].have && g_peers[i].id == from) { p = &g_peers[i]; break; }
                if (!g_peers[i].have && !fr) fr = &g_peers[i];
            }
            if (!p) {
                if (!fr) continue;  // (MAXPEER heard already)
                p = fr;
                memset(p, 0, sizeof *p);
                p->id = from, p->have = 1, p->own = -1, p->ov = -1, p->first_ns = now;
                LOG("[world] hearing player %016llx at %.2f %.2f %.2f (%s body)\n", (unsigned long long)from, v[0], v[1], v[2], b[28] ? "p2" : "p1");
            } else if ((int16_t)(s - p->seq) <= 0) continue;  // (an older one, overtaken)
            p->seq = s, p->heard_ns = now, p->heard++;
            float ax[6];
            bool has_ax = n >= 57;
            if (has_ax) memcpy(ax, b + 33, 24);
            for (int j = 0; has_ax && j < 6; j++) has_ax = isfinite(ax[j]) && fabsf(ax[j]) <= 1.5f;
            peer_take(p, sm, v, v[4], b[28] != 0, has_ax ? ax : NULL);
        }
    } else if (g_self_ahead && me_ok) {  // (the single-copy test: ourselves, g_self_ahead m ahead, on the same beat)
        static uint64_t sent_ms;
        uint64_t ms = now_ms();
        if (ms - sent_ms >= 50) {
            sent_ms = ms;
            Peer *p = &g_peers[0];
            float v[4] = {g_me[0] + sinf(g_me[3]) * g_self_ahead, g_me[1], g_me[2] + cosf(g_me[3]) * g_self_ahead, g_me[3]}, spd = my_speed;
            uint32_t at_ms = (uint32_t)ms;
            // (LARECOMP_GHOST_DELAY=<s>: instead the way we went, <s> seconds later - steps, speed and turns of a real
            // player, with one copy)
            static float gdelay = -1;
            if (gdelay < 0) gdelay = getenv("LARECOMP_GHOST_DELAY") ? (float)atof(getenv("LARECOMP_GHOST_DELAY")) : 0;
            if (gdelay > 0) {
                static struct { uint64_t ms; float v[4], spd, ax[6]; int has_ax; } hist[512];
                static unsigned nh;
                extern int pla_npc_my_axes(float *);
                hist[nh % 512].ms = ms, memcpy(hist[nh % 512].v, (const float *)g_me, 16), hist[nh % 512].spd = my_speed;
                hist[nh % 512].has_ax = pla_npc_my_axes(hist[nh % 512].ax), nh++;
                unsigned k = nh - 1;
                while (k > 0 && nh - 1 - k < 510 && hist[k % 512].ms + (uint64_t)(gdelay * 1000) > ms) k--;
                if (hist[k % 512].ms + (uint64_t)(gdelay * 1000) > ms) k = nh;  // (not that long yet: not there)
                if (k == nh) goto ghost_skip;
                memcpy(v, hist[k % 512].v, 16), spd = hist[k % 512].spd, at_ms = (uint32_t)(hist[k % 512].ms + (uint64_t)(gdelay * 1000));
                g_ghost_ax_ok = hist[k % 512].has_ax;
                memcpy(g_ghost_ax, hist[k % 512].ax, 24);
                // (not on top of us: kept 3 m off, behind us - a person asked for within 1.5 m of the player never came up)
                float ex = v[0] - g_me[0], ez = v[2] - g_me[2], e = sqrtf(ex * ex + ez * ez);
                if (e < 3.0f) {
                    float ux = e > 0.05f ? ex / e : -sinf(g_me[3]), uz = e > 0.05f ? ez / e : -cosf(g_me[3]);
                    v[0] = g_me[0] + ux * 3.0f, v[2] = g_me[2] + uz * 3.0f;
                }
            }
            if (!p->have) memset(p, 0, sizeof *p), p->have = 1, p->id = 1, p->own = -1, p->ov = -1, p->first_ns = now;
            if (gdelay > 0) {  // (our state too, as it was then)
                extern int pla_npc_my_state(uint8_t *, char *, uint32_t *, int, uint32_t *);
                uint8_t ki[14];
                char kt[14];
                uint32_t kv[14];
                int ns = pla_npc_my_state(ki, kt, kv, 14, NULL);
                if (ns) state_heard(p, (uint32_t)(ms + (uint64_t)(gdelay * 1000)), ns, ki, kt, kv);
                extern int pla_npc_my_rstate(uint8_t *, char *, uint32_t *, int, int);
                ns = pla_npc_my_rstate(ki, kt, kv, 14, 1);
                if (ns) state_heard(p, (uint32_t)(ms + (uint64_t)(gdelay * 1000)), ns, ki, kt, kv);
            }
            static int sg = -2;
            if (sg == -2) sg = getenv("LARECOMP_GHOST_GENDER") ? atoi(getenv("LARECOMP_GHOST_GENDER")) : -1;
            p->heard_ns = now, p->heard++;
            {
                extern int pla_npc_my_axes(float *);
                float ax[6];
                bool ok = gdelay > 0 ? g_ghost_ax_ok : pla_npc_my_axes(ax);
                if (gdelay > 0) memcpy(ax, g_ghost_ax, 24);
                peer_take(p, at_ms, v, spd, sg >= 0 ? sg : gender > 0, ok ? ax : NULL);
            }
            static int so = -1;  // (LARECOMP_GHOST_OUTFIT=0: no outfit - the senior's look)
            if (so < 0) so = !(getenv("LARECOMP_GHOST_OUTFIT") && atoi(getenv("LARECOMP_GHOST_OUTFIT")) == 0);
            uint64_t mine[12];
            if (so && pla_npc_my_outfit(mine) && (!p->has_outfit || memcmp(mine, p->outfit, 96))) {
                memcpy(p->outfit, mine, 96), p->has_outfit = 1;
                if (p->own >= 0 && pla_npc_outfit(p->own, p->outfit)) peer_let_go(p, "has an outfit its person can't wear"), p->retry_ns = 0;
            }
        ghost_skip:;
        }
    }
    // (people are made only once we have stood in the world a while: not mid-load, not right after a warp - a jump is
    // over 3 m in one tick, walking or running moves well under that)
    static float jump_at[3];
    static uint64_t jump_ns, valid_ns;
    if (!me_ok) valid_ns = 0;
    else if (!valid_ns) valid_ns = now;
    if (me_ok) {
        if (fabsf(g_me[0] - jump_at[0]) + fabsf(g_me[2] - jump_at[2]) > 3.0f) jump_ns = now;
        jump_at[0] = g_me[0], jump_at[2] = g_me[2];
    }
    bool settled = valid_ns && now - valid_ns > 8000000000ull && now - jump_ns > 3000000000ull;
    // research LARECOMP_WORLD_FAKE=<n>: n made-up players around where we stood when they began - #0 walks a 6 m circle,
    // #1 goes quiet after 40 s, #2 runs back and forth over 20 m, the rest stand 5..60 m out (bodies alternate)
    static int nfake = -1;
    static float fbase[4];
    static uint64_t fstart;
    if (nfake < 0) nfake = getenv("LARECOMP_WORLD_FAKE") ? atoi(getenv("LARECOMP_WORLD_FAKE")) : 0;
    if (nfake > MAXPEER) nfake = MAXPEER;
    static uint64_t fsent;
    static uint64_t fjump;  // (they begin around where we stand once settled, and again after each warp of ours)
    if (fstart && jump_ns != fjump) fstart = 0;
    if (nfake > 0 && me_ok && (settled || fstart) && now_ms() - fsent >= 50) {
        uint64_t ms = now_ms();
        fsent = ms;
        if (!fstart) fstart = ms, fjump = jump_ns, fbase[0] = g_me[0], fbase[1] = g_me[1], fbase[2] = g_me[2], fbase[3] = g_me[3];
        float t = (float)(ms - fstart) * 1e-3f;
        static const float dist[] = {0, 7, 8, 10, 14, 22, 35, 60}, ang[] = {0, 40, -40, 20, -60, 70, -15, 5};
        for (int i = 0; i < nfake; i++) {
            if (i == 1 && t > 40) continue;  // (gone quiet)
            Peer *p = &g_peers[i];
            float v[4], spd = 0;
            if (i == 0) {
                float a = t * 1.5f / 6.0f;
                v[0] = fbase[0] + sinf(fbase[3]) * 10 + sinf(a) * 6, v[2] = fbase[2] + cosf(fbase[3]) * 10 + cosf(a) * 6, v[3] = a + 1.5708f, spd = 1.5f;
            } else if (i == 2) {
                float ph = fmodf(t * 5.0f, 40.0f), x = ph < 20 ? ph : 40 - ph, a = fbase[3] + 1.5708f;
                v[0] = fbase[0] + sinf(fbase[3]) * 6 + sinf(a) * (x - 10), v[2] = fbase[2] + cosf(fbase[3]) * 6 + cosf(a) * (x - 10);
                v[3] = ph < 20 ? a : a + 3.14159f, spd = 5.0f;
            } else {
                float a = fbase[3] + ang[i] * 0.0174533f;
                v[0] = fbase[0] + sinf(a) * dist[i], v[2] = fbase[2] + cosf(a) * dist[i], v[3] = fbase[3] + 3.14159f;
            }
            v[1] = fbase[1];
            if (!p->have) memset(p, 0, sizeof *p), p->have = 1, p->id = 0xfa0e000000000001ull + i, p->own = -1, p->ov = -1, p->first_ns = now;
            p->heard_ns = now, p->heard++;
            peer_take(p, (uint32_t)ms, v, spd, i & 1, NULL);
            static int fo = -1;  // (LARECOMP_WORLD_FAKE_OUTFIT=1: they wear our outfit - the p1 ones; dressed persons)
            if (fo < 0) fo = getenv("LARECOMP_WORLD_FAKE_OUTFIT") && atoi(getenv("LARECOMP_WORLD_FAKE_OUTFIT"));
            extern int pla_npc_my_outfit(uint64_t *);
            if (fo && !(i & 1) && !p->has_outfit && pla_npc_my_outfit(p->outfit)) p->has_outfit = 1;
        }
    }
    // who is shown: the nearest SHOW within OWN_RANGE
    int order[MAXPEER], no = 0;
    for (int i = 0; i < MAXPEER; i++) {
        Peer *p = &g_peers[i];
        if (!p->have) continue;
        if (now - p->heard_ns > 5000000000ull) {
            LOG("[world] player %016llx went quiet\n", (unsigned long long)p->id);
            peer_let_go(p, "left");
            if (p->borrowed) let_go(), g_standin = 0, g_show = 0;
            p->have = 0;
            continue;
        }
        peer_draw(p);
        order[no++] = i;
    }
    for (int i = 1; i < no; i++)  // (nearest first)
        for (int j = i; j > 0; j--) {
            Peer *a = &g_peers[order[j - 1]], *b = &g_peers[order[j]];
            float da = (a->tgt[0] - g_me[0]) * (a->tgt[0] - g_me[0]) + (a->tgt[2] - g_me[2]) * (a->tgt[2] - g_me[2]);
            float db = (b->tgt[0] - g_me[0]) * (b->tgt[0] - g_me[0]) + (b->tgt[2] - g_me[2]) * (b->tgt[2] - g_me[2]);
            if (db < da) { int t = order[j]; order[j] = order[j - 1], order[j - 1] = t; }
        }
    // (SHOW of them: those with a person keep it while among the nearest SHOW+2 and within OWN_RANGE+5, then the nearest
    // others within OWN_RANGE - no person handed back and forth when two are about as near)
    bool wantv[MAXPEER] = {0};
    int nw = 0;
    for (int pass = 0; pass < 2 && me_ok; pass++)
        for (int r = 0; r < no && nw < SHOW; r++) {
            Peer *p = &g_peers[order[r]];
            float dx = p->tgt[0] - g_me[0], dy = p->tgt[1] - g_me[1], dz = p->tgt[2] - g_me[2], d = sqrtf(dx * dx + dy * dy + dz * dz);
            if (wantv[r] || (pass == 0 && (p->own < 0 || r >= SHOW + 2 || d >= OWN_RANGE + 5)) || (pass == 1 && d >= OWN_RANGE)) continue;
            wantv[r] = true, nw++;
        }
    Peer *borrow = NULL;
    for (int r = 0; r < no; r++) {
        Peer *p = &g_peers[order[r]];
        float dx = p->tgt[0] - g_me[0], dy = p->tgt[1] - g_me[1], dz = p->tgt[2] - g_me[2], d = sqrtf(dx * dx + dy * dy + dz * dz);
        bool want = wantv[r];
        if (!want) { if (p->own >= 0) peer_let_go(p, d >= OWN_RANGE ? "is far" : "isn't among the nearest"); continue; }
        if (p->own >= 0 && !pla_npc_state(p->own)) {  // (gone with a level, or never made)
            LOG("[world] player %016llx's person is gone%s\n", (unsigned long long)p->id, p->own_up ? ": another" : " before it came up: another in 10 s");
            if (!p->own_up) p->retry_ns = now + 10000000000ull, p->ask_fail++;
            p->own = -1, p->own_up = 0, p->ov = -1, p->sk = 0, p->far_ns = 0;
        }
        if (p->own >= 0 && pla_npc_state(p->own) == 3) p->own_up = 1, p->ask_fail = 0;
        if (p->own >= 0 && pla_npc_state(p->own) <= 2 && frame % 15 == 0) {  // (still waiting for theirs: a free one up already is taken instead)
            extern void pla_npc_free(int);
            int t = pla_npc_take(p->gender, p->has_outfit ? p->outfit : NULL, p->tgt);
            if (t >= 0) {
                LOG("[world] player %016llx: person %d still not up - the free person %d instead\n", (unsigned long long)p->id, p->own, t);
                pla_npc_free(p->own);
                p->own = t, p->own_up = 0, p->ov = -1, p->sk = 0, p->far_ns = 0, p->order_frame = 0;
                for (int k = 0; k < NOV; k++)
                    if (g_ov[k].on && g_ov_own[k] == t) p->ov = k, p->sk = g_ov[k].sk, g_ov[k].hidden = 0, p->walk_again_ns = now + 4000000000ull, memcpy(p->draw, p->tgt, 16);
            }
        }
        bool jumped = fabsf(p->tgt[0] - p->jump_at[0]) + fabsf(p->tgt[2] - p->jump_at[2]) > 3.0f;  // (in one tick: a warp, not a run)
        memcpy(p->jump_at, p->tgt, 12);
        if (jumped) {
            p->jump_ns = now;
            if (p->own >= 0 && pla_npc_state(p->own) != 3) {  // (asked for where they were before the jump: start over)
                extern void pla_npc_free(int);
                pla_npc_free(p->own), p->own = -1;
            }
        }
        bool peer_settled = now - p->jump_ns > 3000000000ull && now - p->first_ns > 3000000000ull;
        if (p->own < 0 && settled && peer_settled && now >= p->retry_ns) {
            const uint64_t *fit = p->has_outfit ? p->outfit : NULL;
            int t = pla_npc_take(p->gender, fit, p->tgt);
            // (where they are, unless one asked for there never came up - in water, off the ground people stand on:
            // then nearer us, 4 m more each time; ours runs to them / is put there as soon as it is up)
            float at[3] = {p->tgt[0], p->tgt[1], p->tgt[2]};
            if (p->ask_fail && d > 0.5f) {
                float k = fminf(4.0f * p->ask_fail / d, 1.0f);
                for (int j = 0; j < 3; j++) at[j] = p->tgt[j] + (g_me[j] - p->tgt[j]) * k;
                if (k >= 1.0f) at[0] += 2.0f;  // (not on top of us: one asked within 1.5 m of the player never came up)
            }
            p->own = t >= 0 ? t : d < ASK_RANGE ? pla_npc_new(at, p->gender, fit) : -1;
            p->ov = -1, p->sk = 0, p->far_ns = 0;
            for (int k = 0; t >= 0 && k < NOV; k++)
                if (g_ov[k].on && g_ov_own[k] == t) p->ov = k, p->sk = g_ov[k].sk, g_ov[k].hidden = 0, p->walk_again_ns = now + 4000000000ull, memcpy(p->draw, p->tgt, 16);
            if (p->own >= 0) LOG("[world] player %016llx gets %s person %d (%s, %s body) at %.2f %.2f %.2f, %.1f m from us\n", (unsigned long long)p->id,
                                 t >= 0 ? "the free" : "a new", p->own, fit ? "outfit heard" : "no outfit heard", p->gender ? "p2" : "p1", at[0], at[1], at[2], d);
            p->order_frame = 0;
        }
        extern int pla_npc_puppet(int), pla_npc_pos(int, float *);
        extern void pla_npc_follow(int, const float *);
        if (p->own >= 0 && pla_npc_state(p->own) == 3 && pla_npc_puppet(p->own)) {
            // (dressed: walked like a player toward where they are drawn, every tick - hle/pla_npc.c, which puts it
            // where they are when it falls far behind; still over 30 m behind 6 s on, it is let go and another asked for)
            pla_npc_follow(p->own, p->tgt);
            extern void pla_npc_follow_axes(int, const float *, int);
            pla_npc_follow_axes(p->own, p->tax, p->tax_ok);
            state_apply(p);
            float q[3];
            if (pla_npc_pos(p->own, q)) {
                float ex = q[0] - p->tgt[0], ez = q[2] - p->tgt[2];
                if (ex * ex + ez * ez > 900.0f) { if (!p->far_ns) p->far_ns = now; }
                else p->far_ns = 0;
                if (p->far_ns && now - p->far_ns > 6000000000ull) {
                    LOG("[world] player %016llx's person is %.1f m behind them: another asked for\n", (unsigned long long)p->id, sqrtf(ex * ex + ez * ez));
                    int k = p->own;
                    peer_let_go(p, "left its person behind");
                    pla_npc_order(k, q, 0);  // (it stands where it is)
                }
            }
            continue;
        }
        if (p->own >= 0 && pla_npc_state(p->own) == 3) {
            extern void pla_npc_at(int, float *);
            if (!p->sk) {  // (its skeleton: a person posed where it was made)
                float at[3];
                pla_npc_at(p->own, at);
                float bd = 1.2f * 1.2f;  // (the nearest person-sized skeleton within 1.2 m that no other player's person has)
                for (int i = 0; i < NSK; i++) {
                    if (!g_sk[i].sk || g_sk[i].sk == g_player_sk || frame - g_sk[i].frame >= 5 || g_sk[i].bones < 150) continue;
                    float ex = g_sk[i].p[0] - at[0], ez = g_sk[i].p[2] - at[2];
                    if (ex * ex + ez * ez >= bd) continue;
                    bool taken = false;
                    for (int j = 0; j < MAXPEER && !taken; j++) taken = &g_peers[j] != p && g_peers[j].have && g_peers[j].sk == g_sk[i].sk;
                    if (!taken) bd = ex * ex + ez * ez, p->sk = g_sk[i].sk;
                }
                if (p->sk) LOG("[world] player %016llx's person: skeleton %llx\n", (unsigned long long)p->id, (unsigned long long)p->sk);
            }
            float sp[3] = {0};
            bool seen = false;
            for (int i = 0; p->sk && i < NSK; i++)
                if (g_sk[i].sk == p->sk && frame - g_sk[i].frame < 30) sp[0] = g_sk[i].p[0], sp[1] = g_sk[i].p[1], sp[2] = g_sk[i].p[2], seen = true;
            if (seen && p->ov < 0) {
                float ex = sp[0] - p->tgt[0], ez = sp[2] - p->tgt[2];
                float e2 = ex * ex + ez * ez;
                if (e2 > 4.0f) { if (!p->far_ns) p->far_ns = now, memcpy(p->far_at, sp, 12); }
                else p->far_ns = 0;
                // (its navigator isn't walking it - under 1 m in 3 s while over 2 m off - or it can't keep up: over 15 m
                // behind for 6 s - then it's drawn from its body)
                float mx = sp[0] - p->far_at[0], mz = sp[2] - p->far_at[2];
                bool stuck = p->far_ns && now - p->far_ns > 3000000000ull && mx * mx + mz * mz < 1.0f;
                bool lost = p->far_ns && now - p->far_ns > 6000000000ull && e2 > 225.0f;
                if (p->far_ns && now - p->far_ns > 3000000000ull && !stuck && !lost && e2 <= 225.0f) p->far_ns = now, memcpy(p->far_at, sp, 12);
                static float force = -1;  // (research LARECOMP_WORLD_FORCEDRAW=<s>: drawn from its body once, that long after it is up)
                if (force < 0) force = getenv("LARECOMP_WORLD_FORCEDRAW") ? (float)atof(getenv("LARECOMP_WORLD_FORCEDRAW")) : 0;
                static bool forced;
                if (force > 0 && !forced && p->first_ns && now - p->first_ns > (uint64_t)(force * 1e9f)) forced = stuck = true, p->far_ns = now;
                if (stuck || lost) {
                    int k = -1;
                    for (int j = 0; j < NOV && k < 0; j++)
                        if (!g_ov[j].on) k = j;
                    uint64_t body = k >= 0 ? body_at(sp) : 0;
                    if (body) {
                        Over *o = &g_ov[k];
                        memcpy(o->was, (const float *)(uintptr_t)(body + 0x60), 64);
                        o->off[0] = sp[0] - o->was[12], o->off[1] = sp[1] - o->was[13], o->off[2] = sp[2] - o->was[14];
                        memcpy(p->draw, p->tgt, 16);
                        memcpy((void *)o->draw, p->draw, 16);
                        o->sk = p->sk, o->body = body, g_ov_own[k] = p->own, o->on = 1, p->ov = k;
                        // (its navigator is tried again later: soon at first, later each time it falls back soon after)
                        float b = p->backoff < 4 ? 4 : p->backoff;
                        if (p->walked_ns && now - p->walked_ns > 20000000000ull) b = 4;  // (it walked a good while: a new trouble)
                        p->backoff = b * 2 > 32 ? 32 : b * 2, p->walk_again_ns = now + (uint64_t)(b * 1e9f);
                        LOG("[world] player %016llx's person %s %.1f m off: drawn from its body %llx instead\n", (unsigned long long)p->id,
                            stuck ? "stands" : "can't keep up,", sqrtf(e2), (unsigned long long)body);
                    }
                    p->far_ns = 0;
                }
            }
            if (p->ov >= 0 && now >= p->walk_again_ns && g_ov[p->ov].on && !g_ov[p->ov].hidden) {
                // (back to walking: its body stays where it was drawn last - by them - and its navigator gets the next
                // order from there; if it still can't walk it falls back again)
                Over *o = &g_ov[p->ov];
                o->on = 0, g_ov_own[p->ov] = -1;
                p->ov = -1, p->far_ns = 0, p->order_frame = 0, p->walked_ns = now;
                extern void pla_npc_unstick(int, const float *);
                pla_npc_unstick(p->own, p->draw);
                LOG("[world] player %016llx's person: its navigator tried again\n", (unsigned long long)p->id);
            }
            if (p->ov >= 0) {  // (eased toward where they are drawn; a jump over 8 m at once)
                float k = 1.0f - expf(-tick_dt * 12.0f);
                float dx = p->tgt[0] - p->draw[0], dy = p->tgt[1] - p->draw[1], dz = p->tgt[2] - p->draw[2];
                if (dx * dx + dy * dy + dz * dz > 64.0f) k = 1.0f;
                p->draw[0] += dx * k, p->draw[1] += dy * k, p->draw[2] += dz * k;
                p->draw[3] += remainderf(p->tgt[3] - p->draw[3], 6.2831853f) * k;
                memcpy((void *)g_ov[p->ov].draw, p->draw, 16);
            }
        }
        if (p->own >= 0 && p->ov < 0 && pla_npc_state(p->own) == 3 && frame - p->order_frame >= 6) {  // (5 orders a second)
            float mx = p->tgt[0] - p->ordered[0], mz = p->tgt[2] - p->ordered[2];
            static int per = -1;  // (research LARECOMP_NPC_ORDERMODE bit 2: an order every 2 s while standing too)
            if (per < 0) per = getenv("LARECOMP_NPC_ORDERMODE") && (atoi(getenv("LARECOMP_NPC_ORDERMODE")) & 4);
            if (!p->order_frame || mx * mx + mz * mz > 0.25f || (per && frame - p->order_frame >= 60)) {
                pla_npc_order(p->own, p->tgt, p->tgt[4] > 3.6f);
                memcpy(p->ordered, p->tgt, 12), p->order_frame = frame;
            }
        }
        // (a level without placements to copy: a townsperson borrowed for the nearest such player - the old way)
        { extern int pla_npc_can_make(void);
          if (p->own < 0 && !borrow && now - p->first_ns > 3000000000ull && !pla_npc_can_make()) borrow = p; }
    }
    // the borrowed stand-in (fallback): as before, for one player
    for (int i = 0; i < MAXPEER; i++) g_peers[i].borrowed = &g_peers[i] == borrow;
    if (!borrow) {
        if (g_show) LOG("[world] borrowed stand-in let go\n"), let_go(), g_standin = 0;
        g_show = 0;
    } else {
        memcpy(g_peer.tgt, borrow->tgt, 16);
        if (frame % 15 == 0) pick_standin();
        static uint64_t last_ns;
        float dt = last_ns ? (float)(now - last_ns) * 1e-9f : 0.033f;
        last_ns = now;
        float k = 1.0f - expf(-dt * 12.0f);
        float dx = g_peer.tgt[0] - g_draw[0], dy = g_peer.tgt[1] - g_draw[1], dz = g_peer.tgt[2] - g_draw[2];
        if (!g_show || dx * dx + dy * dy + dz * dz > 64.0f) k = 1.0f;
        g_draw[0] += dx * k, g_draw[1] += dy * k, g_draw[2] += dz * k;
        float dyaw = remainderf(g_peer.tgt[3] - g_draw[3], 6.2831853f);
        g_draw[3] = k >= 1.0f ? g_peer.tgt[3] : g_draw[3] + dyaw * k;
        if (!g_show && g_standin) LOG("[world] no person of our own for player %016llx: a townsperson stands in (skeleton %llx)\n", (unsigned long long)borrow->id,
                                      (unsigned long long)g_standin);
        g_show = g_standin != 0;
    }
    static uint64_t last_log;
    if (frame - last_log >= 300) {
        last_log = frame;
        for (int r = 0; r < no; r++) {
            Peer *p = &g_peers[order[r]];
            // (the person-sized skeleton nearest where they are: the seniors have 194)
            float best = 1e9f;
            for (int i = 0; i < NSK; i++) {
                if (!g_sk[i].sk || frame - g_sk[i].frame > 10 || g_sk[i].bones < 150 || g_sk[i].sk == g_player_sk) continue;
                float ex = g_sk[i].p[0] - p->tgt[0], ez = g_sk[i].p[2] - p->tgt[2], e = sqrtf(ex * ex + ez * ez);
                best = e < best ? e : best;
            }
            LOG("[world] player %016llx at %.2f %.2f %.2f yaw %.0f speed %.1f (drawn %.0f ms behind, %u heard) | person %d state %d, a senior %.2f m from there | us %.2f %.2f %.2f speed %.1f\n",
                (unsigned long long)p->id, p->tgt[0], p->tgt[1], p->tgt[2], p->tgt[3] * 57.2958f, p->tgt[4], p->behind, p->heard, p->own, pla_npc_state(p->own),
                best < 1e8f ? best : -1.0f, g_me[0], g_me[1], g_me[2], my_speed);
        }
    }
}

void pla_world_list_near(float r) {  // (research: <live>/npc "near": the skeletons posed lately within r m)
    uint64_t f = g_frame;
    for (int i = 0; i < NSK; i++) {
        uint64_t sk = g_sk[i].sk;
        if (!sk || f - g_sk[i].frame > 10) continue;
        float dx = g_sk[i].p[0] - g_me[0], dy = g_sk[i].p[1] - g_me[1], dz = g_sk[i].p[2] - g_me[2], d = sqrtf(dx * dx + dy * dy + dz * dz);
        if (d > r) continue;
        LOG("[world]   skeleton %llx at %.2f %.2f %.2f (%.1f m) bones %u%s\n", (unsigned long long)sk, g_sk[i].p[0], g_sk[i].p[1], g_sk[i].p[2], d, g_sk[i].bones,
            sk == g_player_sk ? " = player" : "");
    }
}

void pla_world_frame(uint64_t frame) {  // (each game frame: warp.c's warp_frame)
    if (g_on <= 0) return;
    g_frame = frame;
    { extern void pla_npc_frame(uint64_t); pla_npc_frame(frame); }
    world_tick(frame);
    trade_frame();
}

int pla_world_enabled(void) {
    if (g_on < 0) {
        const char *e = getenv("LARECOMP_WORLD"), *s = getenv("LARECOMP_GHOST_SELF");
        g_self_ahead = s ? (float)atof(s) : 0;
        g_on = (e && atoi(e) > 0) || g_self_ahead != 0;
    }
    return g_on;
}

static void world_hooks(void);
__attribute__((constructor)) static void pla_world_init(void) {
    if (pla_world_enabled()) world_hooks();
}
// On a WORLD server (its owner picks, the game follows: runtime/online.c; 2026-12-06 - was the player's setting
// world_players) - decided at boot (runtime/main.c, before the game runs): the server's answer, waited for up to 2.5 s,
// else the mode it had last time (LARECOMP_WORLD=1 turned it on already at load). A server's mode changed while the game
// runs shows at its next start.
void pla_world_settings(void) {
    if (pla_world_enabled() || getenv("LARECOMP_HIDE_PLAYER")) return;
    OnlineInfo oi;
    int have = online_server_info(&oi, 2500);
    if (!have || oi.mode != 1) {
        if (have) LOG("[world] a link server: no shared world\n");
        return;
    }
    LOG("[world] shared world on (a world server%s)\n", have == 2 ? " - as last time: it hasn't answered yet" : "");
    g_on = 1;
    world_hooks();
    extern void pla_npc_start(void), warp_world_start(void);
    pla_npc_start();
    warp_world_start();
}
static void world_hooks(void) {
    if (getenv("LARECOMP_HIDE_PLAYER")) { g_on = 0; return; }  // (that research hooks the same posing)
    if (getenv("LARECOMP_NPC_NOHOOK") && (atoi(getenv("LARECOMP_NPC_NOHOOK")) & 8)) return;
    rt_register_fnhook_at(POSE_FN, pose_hook);
    rt_register_fnhook_at(0x70029c983cull, palette_hook);
}

// ---- the mod API's characters (hle/pla_npc.c): where each is drawn is its posed skeleton - the person-sized one (100+
// bones: people have 122-231, props 2-12) first posed at its spot after it was asked for (the people standing there are
// older). The posing hooks above, switched on for them (with the shared world off, frames counted here).
static int g_track;
void pla_world_track_skeletons(void) {
    if (g_track) return;
    g_track = 1;
    if (g_on <= 0) world_hooks();
    LOG("[world] skeletons followed for scripts' characters\n");
}
void pla_world_api_frame(uint64_t frame) { if (g_on <= 0) g_frame = frame; }
uint64_t pla_world_frame_now(void) { return g_frame; }
uint64_t pla_world_skel_near(const float p[3], float r, unsigned minbones, uint64_t since, const uint64_t *skip, int nskip) {
    uint64_t best = 0, f = g_frame;
    float bd = r * r;
    for (int i = 0; i < NSK; i++) {
        uint64_t sk = g_sk[i].sk;
        if (!sk || sk == g_player_sk || f - g_sk[i].frame >= 5 || g_sk[i].bones < minbones || g_sk[i].first < since) continue;
        float ex = g_sk[i].p[0] - p[0], ez = g_sk[i].p[2] - p[2], d = ex * ex + ez * ez;
        if (d >= bd || fabsf(g_sk[i].p[1] - p[1]) > 2.5f) continue;
        bool taken = false;
        for (int k = 0; k < nskip && !taken; k++) taken = skip[k] == sk;
        if (!taken) bd = d, best = sk;
    }
    return best;
}
int pla_world_skel_pos(uint64_t sk, float out[3]) {  // (0: not posed lately - gone, or far / off screen a while)
    uint64_t f = g_frame;
    unsigned h = (unsigned)((sk * 0x9E3779B97F4A7C15ull) >> 54);
    for (unsigned k = 0; k < 16; k++) {
        unsigned i = (h + k) % NSK;
        if (g_sk[i].sk == sk && f - g_sk[i].frame < 60) { out[0] = g_sk[i].p[0], out[1] = g_sk[i].p[1], out[2] = g_sk[i].p[2]; return 1; }
    }
    return 0;
}

// ---- For scripts (hle/luanet.c: the world API's net / players / chat): a script message's piece travels as 'L' '1' +
// up to 80 bytes (luanet's piece) through the relay, as the rest; who sent it is the relay's word (the server's id).
#include "../worldapi.h"
int world_net_up(void) { return w_send && w_avail && w_avail(); }
uint64_t world_self_id(void) {
    static uint64_t (*self)(void);
    static bool looked;
    if (!looked) looked = true, self = (uint64_t (*)(void))plugins_symbol("larecomp_world_self");
    return self ? self() : 0;
}
void world_net_send(const uint8_t *body, int n) {
    if (n <= 0 || n > 80 || !world_net_up()) return;
    uint8_t b[96] = {'L', '1'};
    memcpy(b + 2, body, (size_t)n);
    w_send(b, 2 + (size_t)n);
}
// where a player's person is drawn (their person up: where it was sent - it walks there, dressed ones follow exactly)
static bool peer_person(const Peer *p, float out[3]) {
    extern int pla_npc_state(int), pla_npc_pos(int, float *);
    if (p->own < 0 || !p->own_up || pla_npc_state(p->own) < 3) return false;
    if (!pla_npc_pos(p->own, out)) memcpy(out, p->tgt, 12);
    return true;
}
int world_players_list(LarecompPlayer *out, int max) {
    int n = 0;
    uint64_t now = plat_now_ns();
    for (int i = 0; i < MAXPEER && n < max; i++) {
        const Peer *p = &g_peers[i];
        if (!p->have || now - p->heard_ns > 5000000000ull) continue;
        LarecompPlayer *o = &out[n++];
        o->id = p->id, o->yaw = p->tgt[3] * 57.29578f;
        memcpy(o->pos, p->tgt, 12);
        o->standin = peer_person(p, o->pos);
        o->dist = g_me_frame ? sqrtf((o->pos[0] - g_me[0]) * (o->pos[0] - g_me[0]) + (o->pos[2] - g_me[2]) * (o->pos[2] - g_me[2])) : -1;
    }
    return n;
}
int world_player_feet(uint64_t id, float feet[3]) {
    for (int i = 0; i < MAXPEER; i++) {
        const Peer *p = &g_peers[i];
        if (!p->have || p->id != id) continue;
        return peer_person(p, feet) ? 1 : 0;
    }
    return -1;
}
