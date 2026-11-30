// (debug) MHGU_DUMMY=1: a training dummy. Outside the camp (nothing can be hit there) the zone's first large monster stands in
// front of the hunter, wherever the hunter faces, in the hunter's area, with its motion stopped, and every hit on it takes 1 HP, so
// it lasts. Each hit is logged with the damage it would have done: for testing attacks without chasing a monster. MHGU_DUMMY=<n>,
// n > 1: its distance in cm instead of 240 (at 350 some attacks don't reach a Volvidon). A good target: quest 404, a Volvidon.
// For comparing Pierce shots, MHGU_DUMMY_FACE=1 faces the monster towards the hunter, MHGU_DUMMY_SCALE fixes its scale,
// and MHGU_DUMMY_AIM fixes the hunter's aim pitch.
// Hooked: the collision manager's update (just before hits are decided) and the monster's HP damage.
#include <math.h>
#include <stdlib.h>

#include "../hle.h"

#define FN_COLLISION   0x36b15cu  // the collision manager's update: attacks against targets, every update
#define FN_EN_DAMAGE   0x29d6f8u  // (enemy, part, damage, kind): takes the damage from its HP
#define FN_EN_SPEED    0x2b0870u  // (enemy, speed s0): its motion's speed
#define G_SENEMY       0x1a51fe0u // sEnemy *: +0x1c the 10 live enemies
#define G_SPLAYER      0x1a85b58u // sPlayer *: +0x1c the 4 player slots
#define G_GAMECONTROL  0x1a8ca48u // sGameControl *: +0x30 our player slot
#define EN_INFO        0x1428u    // enemy: status block: +0x40 position, +0x1b6 network id (below 10000: large)
#define OBJ_POS        0x40u      // player: position
#define OBJ_ROT        0x50u      // player: rotation (quaternion)
#define OBJ_ZONE       0x1054u    // player, enemy: the area (u8; 0 the camp)
#define MAX_EN         10

static float g_dist = 240.0f;
static uint32_t g_dummy;  // the monster held, 0 none
static uint32_t g_updates;
static float g_scale, g_aim;
static bool g_face, g_aim_set;

static uint32_t local_player(void) {
    uint32_t gc = LD32(G_GAMECONTROL), sp = LD32(G_SPLAYER);
    uint32_t slot = gc ? LD32(gc + 0x30) : 4;
    return sp && slot < 4 ? LD32(sp + 0x1c + 4 * slot) : 0;
}

static void hold(Cpu *c) {
    uint32_t pl = local_player(), sen = LD32(G_SENEMY), en = 0;
    g_dummy = 0;
    if (!pl || !sen || !LD8(pl + OBJ_ZONE)) return;
    for (int k = 0; k < MAX_EN && !en; k++) {
        uint32_t e = LD32(sen + 0x1c + 4u * (uint32_t)k), info = e ? LD32(e + EN_INFO) : 0;
        if (info && LD16(info + 0x1b6) < 10000) en = e;
    }
    if (!en) return;
    static uint32_t logged;
    if (logged != en) {
        logged = en;
        LOG("[dummy] holding %08x: scale %.4f %.4f %.4f\n", en, (double)LDF(en + 0x60), (double)LDF(en + 0x64), (double)LDF(en + 0x68));
    }
    if (g_scale > 0) STF(en + 0x60, g_scale), STF(en + 0x64, g_scale), STF(en + 0x68, g_scale);
    if (g_aim_set) STF(pl + 0x14b8, g_aim), STF(pl + 0x14bc, g_aim);
    float qx = LDF(pl + OBJ_ROT), qy = LDF(pl + OBJ_ROT + 4), qz = LDF(pl + OBJ_ROT + 8), qw = LDF(pl + OBJ_ROT + 12);
    float fx = 2 * (qx * qz + qw * qy), fz = 1 - 2 * (qx * qx + qy * qy);  // the hunter's forward, in the ground plane
    uint32_t pos = LD32(en + EN_INFO) + 0x40;
    STF(pos, LDF(pl + OBJ_POS) + fx * g_dist);
    STF(pos + 4, LDF(pl + OBJ_POS + 4));
    STF(pos + 8, LDF(pl + OBJ_POS + 8) + fz * g_dist);
    ST8(en + OBJ_ZONE, LD8(pl + OBJ_ZONE));
    if (g_face) {  // status +0x54: monster heading, 65536 units per turn
        float turn = (atan2f(fx, fz) + 3.14159265f) / 6.28318531f;
        ST32(pos + 0x14, (uint32_t)(int32_t)(turn * 65536.0f) & 0xffffu);
    }
    uint32_t saved[16];
    float s0 = c->v.f[0];
    for (int i = 0; i < 16; i++) saved[i] = c->r[i];
    c->r[0] = en, c->v.f[0] = 0;
    guest_call(c, FN_EN_SPEED);
    for (int i = 0; i < 16; i++) c->r[i] = saved[i];
    c->v.f[0] = s0;
    g_dummy = en;
}

// MHGU_SUMMON=<cm>: the same placing, and the monster stays free: for testing how it fights without looking for it. It is
// placed once, and again after 15 s apart (it changed areas, or the hunter was knocked into another: logged, to count them).
static float g_summon;
static bool g_summoned;
static uint64_t g_apart_since;

static void summon_once(void) {
    uint32_t pl = local_player(), sen = LD32(G_SENEMY), en = 0;
    if (!pl || !sen || !LD8(pl + OBJ_ZONE)) return;
    for (int k = 0; k < MAX_EN && !en; k++) {
        uint32_t e = LD32(sen + 0x1c + 4u * (uint32_t)k), info = e ? LD32(e + EN_INFO) : 0;
        if (info && LD16(info + 0x1b6) < 10000) en = e;
    }
    if (!en) return;
    if (g_summoned) {
        uint64_t now = plat_now_ns();
        if (LD8(en + OBJ_ZONE) == LD8(pl + OBJ_ZONE)) { g_apart_since = 0; return; }
        if (!g_apart_since) {
            g_apart_since = now;
            LOG("[dummy] apart: monster in zone %u, hunter in zone %u\n", LD8(en + OBJ_ZONE), LD8(pl + OBJ_ZONE));
        }
        if (now - g_apart_since < 15000000000ull) return;
        g_apart_since = 0;
    }
    float qx = LDF(pl + OBJ_ROT), qy = LDF(pl + OBJ_ROT + 4), qz = LDF(pl + OBJ_ROT + 8), qw = LDF(pl + OBJ_ROT + 12);
    float fx = 2 * (qx * qz + qw * qy), fz = 1 - 2 * (qx * qx + qy * qy);
    uint32_t pos = LD32(en + EN_INFO) + 0x40;
    STF(pos, LDF(pl + OBJ_POS) + fx * g_summon);
    STF(pos + 4, LDF(pl + OBJ_POS + 4));
    STF(pos + 8, LDF(pl + OBJ_POS + 8) + fz * g_summon);
    ST8(en + OBJ_ZONE, LD8(pl + OBJ_ZONE));
    g_summoned = true;
    LOG("[dummy] summoned the large monster %.0f cm in front of the hunter, zone %u\n", (double)g_summon, LD8(pl + OBJ_ZONE));
}

static void collision(Cpu *c) {
    g_updates++;
    if (g_summon > 0) {
        uint32_t pl = local_player();
        if (pl) ST16(pl + 0x13d6, 5000), ST16(pl + 0x13da, 5000);  // (the hunter's HP and its red part, above any one hit: it lasts as long as the test)
        summon_once();
        // The hunter stays where the first summon found it: knocked out of the area it would be put back in the camp.
        static uint32_t pin_pl;
        static float pin[3];
        if (pl && g_summoned) {
            if (pin_pl != pl) pin_pl = pl, pin[0] = LDF(pl + OBJ_POS), pin[1] = LDF(pl + OBJ_POS + 4), pin[2] = LDF(pl + OBJ_POS + 8);
            STF(pl + OBJ_POS, pin[0]), STF(pl + OBJ_POS + 4, pin[1]), STF(pl + OBJ_POS + 8, pin[2]);
        }
    } else {
        hold(c);
    }
    fnhook_call_original(c, FN_COLLISION);
}

static void damage(Cpu *c) {
    if (c->r[0] == g_dummy) {
        uint32_t pl = local_player();
        LOG("[dummy] hit: part %u, damage %d, kind %u, update %u, %.1f ms, aim %.2f, scale %.3f\n",
            c->r[1], (int)c->r[2], c->r[3], g_updates, (double)(plat_now_ns() / 100000ull) / 10.0,
            pl ? (double)LDF(pl + 0x14b8) : 0.0, (double)LDF(g_dummy + 0x60));
        c->r[2] = 1;
    }
    fnhook_call_original(c, FN_EN_DAMAGE);
}

void dummy_init(void) {
    const char *e = getenv("MHGU_SUMMON");
    if (e && *e && atoi(e) > 0) {
        g_summon = (float)atoi(e);
        fnhook_set(FN_COLLISION, hle_register("dummy:collision", collision));
        return;
    }
    e = getenv("MHGU_DUMMY");
    if (!e || !*e || !atoi(e)) return;
    if (atoi(e) > 1) g_dist = (float)atoi(e);
    e = getenv("MHGU_DUMMY_FACE");
    g_face = e && atoi(e);
    e = getenv("MHGU_DUMMY_SCALE");
    g_scale = e ? strtof(e, NULL) : 0;
    e = getenv("MHGU_DUMMY_AIM");
    g_aim_set = e && *e;
    if (g_aim_set) g_aim = strtof(e, NULL);
    fnhook_set(FN_COLLISION, hle_register("dummy:collision", collision));
    fnhook_set(FN_EN_DAMAGE, hle_register("dummy:damage", damage));
    LOG("[dummy] the zone's large monster stands %.0f cm in front of the hunter, outside the camp\n", (double)g_dist);
}
