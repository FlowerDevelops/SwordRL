/*
 * swordsim.c - authoritative 26.4 sword-PvP engine. See include/swordsim.h
 * and README.md for the formula-by-formula source map and tick order.
 */
#include "swordsim.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ------------------------------------------------------------------ */
/* RNG (xorshift64*) - seeded from the ping config hash (config_hash),   */
/* knockback degenerate direction, unbreaking rolls.                  */
/* ------------------------------------------------------------------ */
static uint64_t rng_next(Sim *s) {
    uint64_t x = s->rng_state;
    if (x == 0) x = 0x9E3779B97F4A7C15ULL;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    s->rng_state = x;
    return x * 0x2545F4914F6CDD1DULL;
}
static double rng_double(Sim *s) { /* [0,1) */
    return (double)(rng_next(s) >> 11) * (1.0 / 9007199254740992.0);
}


/* ------------------------------------------------------------------ */
/* Mth.sin/cos lookup table (Mth.java: 65536 entries)                  */
/* ------------------------------------------------------------------ */
static float MC_SIN_TABLE[65536];
static bool mc_sin_ready = false;
static void mc_sin_init(void) {
    if (mc_sin_ready) return;
    for (int i = 0; i < 65536; i++)
        MC_SIN_TABLE[i] = (float)sin((double)i * (2.0 * M_PI / 65536.0));
    mc_sin_ready = true;
}
float sim_mth_sin(double i) {
    mc_sin_init();
    if (i >= 0.0) return MC_SIN_TABLE[(int)(((long)(i * 10430.378350470453 + 0.5)) & 0xFFFFL)];
    return -MC_SIN_TABLE[(int)(((long)(-i * 10430.378350470453 + 0.5)) & 0xFFFFL)];
}
float sim_mth_cos(double i) {
    mc_sin_init();
    if (i >= 0.0) return MC_SIN_TABLE[(int)(((long)(i * 10430.378350470453 + 16384.0 + 0.5)) & 0xFFFFL)];
    return MC_SIN_TABLE[(int)(((long)(-i * 10430.378350470453 + 16384.0 + 0.5)) & 0xFFFFL)];
}
static double yaw_rad(float yaw_deg) { /* (float)Math.PI/180 float arithmetic, then widened */
    return (double)(yaw_deg * ((float)M_PI / 180.0f));
}
static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

float sim_wrap_degrees(float a) {
    while (a >= 180.0f) a -= 360.0f;
    while (a < -180.0f) a += 360.0f;
    return a;
}
void sim_vec_look(float yaw_deg, float pitch_deg, SimVec3 *out) {
    /* Entity.calculateViewVector */
    double real_x = (double)(pitch_deg * ((float)M_PI / 180.0f));
    double real_y = -(double)(yaw_deg * ((float)M_PI / 180.0f));
    double y_cos = sim_mth_cos(real_y), y_sin = sim_mth_sin(real_y);
    double x_cos = sim_mth_cos(real_x), x_sin = sim_mth_sin(real_x);
    out->x = y_sin * x_cos; out->y = -x_sin; out->z = y_cos * x_cos;
}

/* ------------------------------------------------------------------ */
/* Geometry                                                            */
/* ------------------------------------------------------------------ */
SimVec3 sim_eye_pos(const SimFighterState *f) {
    SimVec3 e = { f->pos.x, f->pos.y + MC_PLAYER_EYE, f->pos.z };
    return e;
}
SimVec3 sim_hitbox_center(SimVec3 feet) {
    SimVec3 c = { feet.x, feet.y + MC_PLAYER_HEIGHT * 0.5, feet.z };
    return c;
}
static void player_aabb(SimVec3 feet, double mn[3], double mx[3]) {
    mn[0] = feet.x - MC_PLAYER_HALF_WIDTH; mx[0] = feet.x + MC_PLAYER_HALF_WIDTH;
    mn[1] = feet.y;                        mx[1] = feet.y + MC_PLAYER_HEIGHT;
    mn[2] = feet.z - MC_PLAYER_HALF_WIDTH; mx[2] = feet.z + MC_PLAYER_HALF_WIDTH;
}
double sim_dist_to_player_aabb(SimVec3 p, SimVec3 target_feet) {
    double mn[3], mx[3]; player_aabb(target_feet, mn, mx);
    double pt[3] = { p.x, p.y, p.z }; double d2 = 0.0;
    for (int i = 0; i < 3; i++) {
        double d = 0.0;
        if (pt[i] < mn[i]) d = mn[i] - pt[i];
        else if (pt[i] > mx[i]) d = pt[i] - mx[i];
        d2 += d * d;
    }
    return sqrt(d2);
}
double sim_raycast_player(SimVec3 eye, SimVec3 dir, SimVec3 target_feet, SimVec3 *hit_point) {
    double mn[3], mx[3]; player_aabb(target_feet, mn, mx);
    double o[3] = { eye.x, eye.y, eye.z }, d[3] = { dir.x, dir.y, dir.z };
    double tmin = 0.0, tmax = 4.5; /* LocalPlayer.pick: maxDistance = max(4.5, 3.0) */
    for (int i = 0; i < 3; i++) {
        if (fabs(d[i]) < 1e-12) {
            if (o[i] < mn[i] || o[i] > mx[i]) return -1.0;
        } else {
            double t1 = (mn[i] - o[i]) / d[i], t2 = (mx[i] - o[i]) / d[i];
            if (t1 > t2) { double tmp = t1; t1 = t2; t2 = tmp; }
            if (t1 > tmin) tmin = t1;
            if (t2 < tmax) tmax = t2;
            if (tmin > tmax) return -1.0;
        }
    }
    if (hit_point) { hit_point->x = o[0] + d[0] * tmin; hit_point->y = o[1] + d[1] * tmin; hit_point->z = o[2] + d[2] * tmin; }
    return tmin;
}
static SimVec3 closest_on_aabb(SimVec3 p, SimVec3 feet) {
    double mn[3], mx[3]; player_aabb(feet, mn, mx);
    double pt[3] = { p.x, p.y, p.z }; double r[3];
    for (int i = 0; i < 3; i++) r[i] = clampd(pt[i], mn[i], mx[i]);
    SimVec3 v = { r[0], r[1], r[2] }; return v;
}
static void aim_at(SimVec3 eye, float yaw, float pitch, SimVec3 target, float *dyaw, float *dpitch, double *dist) {
    double dx = target.x - eye.x, dy = target.y - eye.y, dz = target.z - eye.z;
    double horiz = sqrt(dx * dx + dz * dz);
    double full = sqrt(dx * dx + dy * dy + dz * dz);
    float yaw_to = (float)(atan2(-dx, dz) * 180.0 / M_PI);
    float pitch_to = (float)(-asin(clampd(full > 0 ? dy / full : 0.0, -1.0, 1.0)) * 180.0 / M_PI);
    (void)horiz;
    *dyaw = sim_wrap_degrees(yaw_to - yaw);
    *dpitch = pitch_to - pitch;
    if (dist) *dist = full;
    /* caller can recover absolute targets via dyaw+yaw if needed */
}
void sim_compute_aim(SimVec3 eye, float yaw, float pitch, SimVec3 target_feet, SimAim *out) {
    memset(out, 0, sizeof(*out));
    SimVec3 center = sim_hitbox_center(target_feet);
    SimVec3 closest = closest_on_aabb(eye, target_feet);
    out->closest_point = closest;
    float dc_yaw, dc_pitch; double dc_dist;
    aim_at(eye, yaw, pitch, center, &dc_yaw, &dc_pitch, &dc_dist);
    out->yaw_to_center = sim_wrap_degrees(yaw + dc_yaw);
    out->pitch_to_center = pitch + dc_pitch;
    out->yaw_err_center = dc_yaw; out->pitch_err_center = dc_pitch;
    out->dist_eye_to_center = dc_dist;
    float a1 = sqrtf(dc_yaw * dc_yaw + dc_pitch * dc_pitch);
    out->angle_err_center = a1; /* small-angle approx is wrong far off-axis; recomputed below */
    /* exact 3D angle between look vec and direction to target */
    SimVec3 look; sim_vec_look(yaw, pitch, &look);
    double vx = center.x - eye.x, vy = center.y - eye.y, vz = center.z - eye.z;
    double vl = sqrt(vx * vx + vy * vy + vz * vz);
    if (vl > 0) {
        double dot = clampd((look.x * vx + look.y * vy + look.z * vz) / vl, -1.0, 1.0);
        out->angle_err_center = (float)(acos(dot) * 180.0 / M_PI);
    }
    float cl_yaw, cl_pitch;
    aim_at(eye, yaw, pitch, closest, &cl_yaw, &cl_pitch, &out->dist_eye_to_aabb);
    out->yaw_to_closest = sim_wrap_degrees(yaw + cl_yaw);
    out->pitch_to_closest = pitch + cl_pitch;
    out->yaw_err_closest = cl_yaw; out->pitch_err_closest = cl_pitch;
    vx = closest.x - eye.x; vy = closest.y - eye.y; vz = closest.z - eye.z;
    vl = sqrt(vx * vx + vy * vy + vz * vz);
    if (vl > 0) {
        double dot = clampd((look.x * vx + look.y * vy + look.z * vz) / vl, -1.0, 1.0);
        out->angle_err_closest = (float)(acos(dot) * 180.0 / M_PI);
    } else out->angle_err_closest = 0.0f;
    SimVec3 hit; double hd = sim_raycast_player(eye, look, target_feet, &hit);
    out->hit_dist = hd; out->hit_point = hit;
    /* filterHitResult: hit point must be closer than ENTITY_INTERACTION_RANGE (3.0) */
    out->crosshair_on_target = (hd >= 0.0 && hd < (double)MC_ENTITY_RANGE);
}

/* ------------------------------------------------------------------ */
/* Mouse conversion (MouseHandler.turnPlayer, smooth camera off)       */
/* ------------------------------------------------------------------ */
float sim_sensitivity_factor(float sens) {
    double ss = (double)sens * 0.6 + 0.2;
    return (float)(ss * ss * ss * 8.0);
}
float sim_yaw_per_count(float sens) { return sim_sensitivity_factor(sens) * 0.15f; }
float sim_pitch_per_count(float sens) { return sim_sensitivity_factor(sens) * 0.15f; }
void sim_look_delta_to_counts(float sens, float dyaw_deg, float dpitch_deg, double *dx_counts, double *dy_counts) {
    float per = sim_yaw_per_count(sens);
    *dx_counts = per != 0.0f ? (double)dyaw_deg / (double)per : 0.0;
    *dy_counts = per != 0.0f ? (double)dpitch_deg / (double)per : 0.0;
}

/* ------------------------------------------------------------------ */
/* Config                                                              */
/* ------------------------------------------------------------------ */
SimInput sim_input_default(void) { SimInput in; memset(&in, 0, sizeof(in)); return in; }

SimConfig sim_config_default(void) {
    SimConfig c; memset(&c, 0, sizeof(c));
    c.seed = 1;
    c.start_distance = 26.0;
    c.sens[0] = c.sens[1] = 0.5f;
    c.ping_ms[0] = c.ping_ms[1] = 0;
    c.up_ms[0] = c.up_ms[1] = -1;
    c.down_ms[0] = c.down_ms[1] = -1;
    c.jitter_ms[0] = c.jitter_ms[1] = 0;
    c.ping_randomize = true;
    c.ping_rand_min_ms = 10;
    c.ping_rand_max_ms = 30;
    c.ping_walk[0] = c.ping_walk[1] = false;
    c.ping_walk_bound_ms = 2.5;
    c.max_ticks = 0;
    c.full_observation = false;
    c.log_enabled = true;
    c.log_path[0] = '\0';
    c.match_id[0] = '\0';
    return c;
}
static uint64_t splitmix64(uint64_t x) {
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}
void sim_config_apply_ping(SimConfig *cfg) {
    int lo = cfg->ping_rand_min_ms, hi = cfg->ping_rand_max_ms;
    if (hi < lo) { int tmp = lo; lo = hi; hi = tmp; }
    if (lo < 0) lo = 0;
    for (int p = 0; p < 2; p++) {
        bool unspecified = (cfg->ping_ms[p] == 0 && cfg->up_ms[p] < 0 && cfg->down_ms[p] < 0);
        if (cfg->ping_randomize && unspecified) {
            /* Per-episode draw: pure function of (seed, player, range). */
            uint64_t h = splitmix64(cfg->seed ^ (0xD1B54A32D192ED03ULL * (uint64_t)(p + 1)) ^ (uint64_t)(lo * 1000003 + hi));
            cfg->ping_ms[p] = lo + (hi > lo ? (int)(h % (uint64_t)(hi - lo + 1)) : 0);
            /* bounded-drift walk is enabled for drawn players in sim_create */
        }
        if (cfg->up_ms[p] < 0) cfg->up_ms[p] = cfg->ping_ms[p] / 2;
        if (cfg->down_ms[p] < 0) cfg->down_ms[p] = cfg->ping_ms[p] / 2;
    }
}
static int ms_to_ticks(int ms) {
    if (ms <= 0) return 0;
    long t = lround((double)ms / 50.0);
    return t < 0 ? 0 : (int)t;
}
static int up_ticks_for(const Sim *sim, int p) { return ms_to_ticks(sim->cfg.up_ms[p]); }
/* Sub-tick downlink delay, realized analytically with the correct mean:
 * delay(t) = floor((t+1)*frac) - floor(t*frac), frac = down_ms/50.
 * For 5-15 ms downlinks this is mostly 0 with an occasional 1-tick slip,
 * long-run mean exactly down_ms/50 ticks — instead of rounding to 0. */
static int down_ticks_at(const Sim *sim, int p, long tick) {
    double frac = (double)sim->cfg.down_ms[p] / 50.0;
    if (frac <= 0.0) return 0;
    return (int)(floor((double)(tick + 1) * frac) - floor((double)tick * frac));
}
static int down_ticks_for(const Sim *sim, int p) { return down_ticks_at(sim, p, sim->tick); }

/* Gear-derived dynamic values (pieces break at durability 0) */
static bool sword_alive(const SimFighterState *f) { return f->sword_durability > 0; }
static float attack_delay(const SimFighterState *f) { return sword_alive(f) ? MC_ATTACK_DELAY_TICKS : (20.0f / 4.0f); }
static float attack_scale_of(const SimFighterState *f) {
    return clampf(((float)f->attack_ticker + 0.5f) / attack_delay(f), 0.0f, 1.0f);
}
static float armor_value_of(const SimFighterState *f) {
    static const float def[4] = { 3.0f, 8.0f, 6.0f, 3.0f }; /* head, chest, legs, boots */
    float s = 0; for (int i = 0; i < 4; i++) if (f->armor_durability[i] > 0) s += def[i];
    return s;
}
static float toughness_of(const SimFighterState *f) {
    float s = 0; for (int i = 0; i < 4; i++) if (f->armor_durability[i] > 0) s += 2.0f;
    return s;
}
static float epf_of(const SimFighterState *f) {
    float s = 0; for (int i = 0; i < 4; i++) if (f->armor_durability[i] > 0) s += 4.0f;
    return s;
}

/* ------------------------------------------------------------------ */
/* Events + logging                                                    */
/* ------------------------------------------------------------------ */
static void log_event_line(Sim *sim, const SimEvent *e) {
    if (!sim->log) return;
    switch (e->type) {
    case SIM_EV_CLIENT_HIT:
        fprintf(sim->log, "E %ld P%d CLIENT_HIT opp=P%d client_ticker=%d client_scale=%.6f distAABB=%.6f hitDist=%.6f\n",
                e->tick, e->player, e->other, (int)e->a, e->b, e->c, e->d);
        break;
    case SIM_EV_CLIENT_MISS:
        fprintf(sim->log, "E %ld P%d CLIENT_MISS missTime=10 client_scale=%.6f aimErrYawClosest=%.4f aimErrPitchClosest=%.4f (ticker reset)\n",
                e->tick, e->player, e->b, e->c, e->d);
        break;
    case SIM_EV_CLIENT_BLOCK:
        fprintf(sim->log, "E %ld P%d CLIENT_BLOCK_GROUND groundDist=%.6f hitDist=%.6f (swing, no packet, ticker kept)\n",
                e->tick, e->player, e->a, e->b);
        break;
    case SIM_EV_CLIENT_SUPPRESSED:
        fprintf(sim->log, "E %ld P%d CLIENT_SUPPRESSED missTime=%d (attack ignored)\n", e->tick, e->player, (int)e->a);
        break;
    case SIM_EV_SERVER_REJECT_RANGE:
        fprintf(sim->log, "E %ld P%d SERVER_REJECT_RANGE opp=P%d eyeToAABB=%.6f limit=%.6f issuedTick=%ld\n",
                e->tick, e->player, e->other, e->a, e->b, (long)e->c);
        break;
    case SIM_EV_HIT_NO_DAMAGE:
        fprintf(sim->log, "E %ld P%d HIT_NO_DAMAGE opp=P%d total=%.6f lastHurt=%.6f dmgCooldown=%d issuedTick=%ld\n",
                e->tick, e->player, e->other, e->a, e->b, (int)e->c, (long)e->d);
        break;
    case SIM_EV_HIT: {
        const SimHitBreakdown *h = &sim->last_hit[e->player];
        fprintf(sim->log, "E %ld P%d HIT opp=P%d scale=%.6f full=%d crit=%d kbAtk=%d sweep=%d total=%.6f afterArmor=%.6f afterMagic=%.6f hp=%.4f->%.4f tookFull=%d defaultKB=%.4f extraKB=%.4f velV={%.6f,%.6f,%.6f} velAfterDef={%.6f,%.6f,%.6f} velAfterExtra={%.6f,%.6f,%.6f} issuedTick=%ld\n",
                e->tick, e->player, e->other, h->attack_scale, h->full_strength, h->crit, h->knockback_attack, h->sweep,
                h->total_damage, h->after_armor, h->after_magic, h->health_before, h->health_after, h->took_full_damage,
                h->default_kb_power, h->extra_kb_power,
                h->vel_before_default.x, h->vel_before_default.y, h->vel_before_default.z,
                h->vel_after_default.x, h->vel_after_default.y, h->vel_after_default.z,
                h->vel_after_extra.x, h->vel_after_extra.y, h->vel_after_extra.z, (long)e->a);
        break; }
    case SIM_EV_KNOCKBACK:
        fprintf(sim->log, "E %ld P%d KNOCKBACK %s power=%.6f srcYaw=%.4f velBeforeXZ={%.6f,%.6f} (full vel in HIT line)\n",
                e->tick, e->player, (e->flags & 1) ? "DEFAULT" : ((e->flags & 2) ? "EXTRA_UNSYNCED(no motion packet, victim unmoved)" : "EXTRA"), e->a, e->b, e->c, e->d);
        break;
    case SIM_EV_FALL_DAMAGE:
        fprintf(sim->log, "E %ld P%d FALL_DAMAGE raw=%d fallDist=%.6f hpAfter=%.4f\n", e->tick, e->player, (int)e->a, e->b, e->c);
        break;
    case SIM_EV_REGEN:
        fprintf(sim->log, "E %ld P%d REGEN heal=%.6f satSpent=%.4f hp=%.4f sat=%.4f\n", e->tick, e->player, e->a, e->b, e->c, e->d);
        break;
    case SIM_EV_DEATH:
        fprintf(sim->log, "E %ld P%d DEATH killer=%d ticks=%ld\n", e->tick, e->player, e->other, e->tick);
        break;
    case SIM_EV_SPRINT_ON:
        fprintf(sim->log, "E %ld P%d SPRINT_ON via=%d\n", e->tick, e->player, (int)e->a);
        break;
    case SIM_EV_SPRINT_OFF:
        fprintf(sim->log, "E %ld P%d SPRINT_OFF via=%d\n", e->tick, e->player, (int)e->a);
        break;
    default: break;
    }
}
static void push_event(Sim *sim, SimEventType type, int player, int other, float a, float b, float c, float d, int flags) {
    if (sim->event_count < (int)(sizeof(sim->events) / sizeof(sim->events[0]))) {
        SimEvent *e = &sim->events[sim->event_count++];
        e->type = type; e->tick = sim->tick; e->player = player; e->other = other;
        e->a = a; e->b = b; e->c = c; e->d = d; e->flags = flags;
    }
    SimEvent tmp; tmp.type = type; tmp.tick = sim->tick; tmp.player = player; tmp.other = other;
    tmp.a = a; tmp.b = b; tmp.c = c; tmp.d = d; tmp.flags = flags;
    log_event_line(sim, &tmp);
}

/* ------------------------------------------------------------------ */
/* Creation                                                            */
/* ------------------------------------------------------------------ */
static void init_fighter(SimFighterState *f, SimVec3 pos, float yaw) {
    memset(f, 0, sizeof(*f));
    f->tick = -1;
    f->pos = pos;
    f->yaw = yaw; f->pitch = 0.0f;
    f->on_ground = true;
    f->health = MC_MAX_HEALTH;
    f->attack_ticker = 9999; /* long-idle: scale clamps to 1 like a fresh player who never attacked in this fight */
    /* Player.attackStrengthTicker starts 0 and increments every tick; after
     * 12+ ticks of approach it is full anyway. Starting full matches a real
     * spawn-then-walk-in. Logged in header. */
    f->food_level = MC_START_FOOD;
    f->saturation = MC_START_SATURATION;
    f->exhaustion = 0.0f;
    f->sword_durability = 1561;             /* ToolMaterial.DIAMOND durability */
    f->armor_durability[0] = 363;           /* 33 * 11 helmet */
    f->armor_durability[1] = 528;           /* 33 * 16 chestplate */
    f->armor_durability[2] = 495;           /* 33 * 15 leggings */
    f->armor_durability[3] = 429;           /* 33 * 13 boots */
    f->attack_scale = attack_scale_of(f);
    f->vel = (SimVec3){ 0, 0, 0 };
}
/* Determinism contract: the engine's stochastic rolls (lag jitter,
 * unbreaking, knockback degenerate direction) are a pure function of the
 * ping/lag config (plus sens/start distance, which are part of the run
 * config). cfg.seed deliberately does NOT feed this RNG: same inputs +
 * same ping config always produce the same trajectory and log, regardless
 * of seed. (In the CLI, --seed only varies the demo bots' policies, i.e.
 * it varies the inputs themselves.) */
static uint64_t config_hash(const SimConfig *cfg) {
    uint64_t h = 1469598103934665603ULL; /* FNV offset basis */
    const uint64_t prime = 1099511628211ULL;
    /* Hash the EFFECTIVE lag config (post apply_ping): up/down/jitter only.
     * ping_ms is redundant once up/down are derived, and including it would
     * make the hash depend on how the config was spelled. */
    int vals[6] = { cfg->up_ms[0], cfg->up_ms[1], cfg->down_ms[0], cfg->down_ms[1],
                    cfg->jitter_ms[0], cfg->jitter_ms[1] };
    for (int i = 0; i < 6; i++) { h ^= (uint64_t)(vals[i] + 100000); h *= prime; }
    for (int p = 0; p < 2; p++) {
        uint64_t bits; float s = cfg->sens[p];
        memcpy(&bits, &s, sizeof(s)); bits &= 0xffffffffULL;
        h ^= bits + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
        h ^= (uint64_t)(cfg->ping_walk[p] ? 0x51AB3FULL : 0x1234567ULL) + (h << 6) + (h >> 2);
    }
    {
        uint64_t bits; double d = cfg->ping_walk_bound_ms;
        memcpy(&bits, &d, sizeof(d));
        h ^= bits + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
    }
    {
        uint64_t bits; double d = cfg->start_distance;
        memcpy(&bits, &d, sizeof(d));
        h ^= bits + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
    }
    h ^= h >> 33; h *= 0xff51afd7ed558ccdULL; h ^= h >> 33;
    return h ? h : 0x9E3779B97F4A7C15ULL;
}
Sim *sim_create(const SimConfig *cfg_) {
    Sim *sim = (Sim *)calloc(1, sizeof(Sim));
    if (!sim) return NULL;
    SimConfig cfg = cfg_ ? *cfg_ : sim_config_default();
    /* Normalize walk flags BEFORE the ping draw/hash: a player whose ping is
     * drawn gets bounded-drift walk. (Replay restores the same flags from
     * the header, so both spellings hash identically.) */
    for (int p = 0; p < 2; p++) {
        bool drawn = cfg.ping_randomize && cfg.ping_ms[p] == 0 && cfg.up_ms[p] < 0 && cfg.down_ms[p] < 0;
        if (drawn) cfg.ping_walk[p] = true;
        sim->lag_walk_active[p] = cfg.ping_walk[p];
    }
    sim_config_apply_ping(&cfg);
    sim->cfg = cfg;
    sim->rng_state = config_hash(&cfg);
    sim->tick = 0;
    sim->winner = -1;
    double half = cfg.start_distance * 0.5;
    init_fighter(&sim->fighter[0], (SimVec3){ -half, 0, 0 }, -90.0f); /* face +X */
    init_fighter(&sim->fighter[1], (SimVec3){ half, 0, 0 }, 90.0f);   /* face -X */
    for (int p = 0; p < 2; p++) {
        sim->init_state[p] = sim->fighter[p];
        sim->snaps[p][255] = sim->fighter[p]; /* tick -1 slot */
        sim->client_yaw[p] = sim->fighter[p].yaw;
        sim->client_pitch[p] = 0.0f;
        sim->client_ticker[p] = sim->fighter[p].attack_ticker;
        sim->srv_keys[p] = sim_input_default();
    }
    if (cfg.log_enabled) {
        char path[320];
        char id[64];
        /* Deterministic match id: pure function of the lag/sens/dist config
         * (no time, no seed) so identical runs produce identical logs. */
        if (cfg.match_id[0]) snprintf(id, sizeof(id), "%s", cfg.match_id);
        else snprintf(id, sizeof(id), "%08llx", (unsigned long long)(config_hash(&cfg) & 0xffffffffULL));
        if (cfg.log_path[0]) {
            snprintf(path, sizeof(path), "%s", cfg.log_path);
        } else {
            snprintf(path, sizeof(path), "./match-%s.txt", id);
            /* uniqueness: never clobber an older match log (header records the
             * deterministic id, not the suffixed filename, so content stays
             * byte-identical across reruns) */
            for (int k = 1; k < 1000; k++) {
                FILE *probe = fopen(path, "r");
                if (!probe) break;
                fclose(probe);
                snprintf(path, sizeof(path), "./match-%s-%d.txt", id, k);
            }
        }
        sim->log = fopen(path, "w");
        if (sim->log) {
            snprintf(sim->log_filename, sizeof(sim->log_filename), "%s", path);
            fprintf(sim->log, "# SwordPVP match log - Minecraft %s rules, C engine (swordsim)\n", SIM_MC_VERSION);
            fprintf(sim->log, "# match_id=%s seed=%llu start_distance=%.6f max_ticks=%d full_observation=%d\n",
                    id, (unsigned long long)cfg.seed, cfg.start_distance, cfg.max_ticks, (int)cfg.full_observation);
            fprintf(sim->log, "# sens=[%.6f,%.6f] ping_ms=[%d,%d] up_ms=[%d,%d] down_ms=[%d,%d] jitter_ms=[%d,%d] ping_walk=[%d,%d] ping_walk_bound=%.6f\n",
                    cfg.sens[0], cfg.sens[1], cfg.ping_ms[0], cfg.ping_ms[1], cfg.up_ms[0], cfg.up_ms[1],
                    cfg.down_ms[0], cfg.down_ms[1], cfg.jitter_ms[0], cfg.jitter_ms[1],
                    (int)cfg.ping_walk[0], (int)cfg.ping_walk[1], cfg.ping_walk_bound_ms);
            fprintf(sim->log, "# gear P0/P1: diamond_sword sharpness5 unbreaking3 (dmgAttr=7 speedAttr=1.6 delay=12.5t); full diamond armor protection4 unbreaking3 (armor=20 toughness=8 EPF=16); no shield/offhand/consumables\n");
            fprintf(sim->log, "# start: P0 pos=(%.4f,0,0) yaw=-90 (faces +X) | P1 pos=(%.4f,0,0) yaw=90 (faces -X) | hp=20 food=20 saturation=5.0 exhaustion=0 | attack_ticker=9999 (full charge, as after approach walk-in)\n", -half, half);
            fprintf(sim->log, "# PER-TICK LINE FORMAT (space separated key=value, full double precision so inputs can be re-fed to sim_step to recreate the match):\n");
            fprintf(sim->log, "# T <tick> P<p> IN keys=<FWD=1,BACK=2,LEFT=4,RIGHT=8,JUMP=16,SPRINT=32,SHIFT=64 bitmask> atk=<0/1> mdx=<raw counts> mdy=<raw counts> | SRV(applied this tick) keys=<mask> mdx=<counts> mdy=<counts> | ST x= y= z= vx= vy= vz= yaw= pitch= ground= sprint= hp= food= sat= exh= ticker= scale= dmgcd= hurttime= nojump= fall= sworddur= armordur=<h,c,l,b> | AIM yawToCenter= pitchToCenter= errYawC= errPitchC= angleErrC= yawToClosest= errYawClosest= errPitchClosest= distCenter= distAABB= crosshair=<0/1> hitDist= oppPerc={x,y,z,velx,vely,velz,yaw,pitch,hp,tick} client={yaw,pitch,ticker,scale,missTime}\n");
            fprintf(sim->log, "# AIM is vs the PERCEIVED opponent (downlink-delayed snapshot) using client yaw/eye; oppPerc gives that snapshot. Events (E ...) are printed in tick phase order: client stage, then server delivery/attacks, then T lines at end of tick.\n");
            fflush(sim->log);
        }
    }
    return sim;
}
void sim_destroy(Sim *sim) {
    if (!sim) return;
    if (sim->log) fclose(sim->log);
    free(sim);
}
long sim_tick(const Sim *sim) { return sim ? sim->tick : -1; }
void sim_teleport(Sim *sim, int p, SimVec3 pos, float yaw, float pitch) {
    if (!sim || p < 0 || p > 1) return;
    sim->fighter[p].pos = pos; sim->fighter[p].yaw = yaw; sim->fighter[p].pitch = pitch;
    sim->client_yaw[p] = yaw; sim->client_pitch[p] = pitch;
    /* keep pre-tick-0 perception consistent with the new spawn point */
    sim->init_state[p].pos = pos; sim->init_state[p].yaw = yaw; sim->init_state[p].pitch = pitch;
    sim->snaps[p][255] = sim->init_state[p];
}
void sim_set_velocity(Sim *sim, int p, SimVec3 vel) { if (sim && p >= 0 && p < 2) sim->fighter[p].vel = vel; }
void sim_debug_set_health(Sim *sim, int p, float hp) { if (sim && p >= 0 && p < 2) sim->fighter[p].health = hp; }

/* ------------------------------------------------------------------ */
/* Snapshots / perception                                              */
/* ------------------------------------------------------------------ */
static const SimFighterState *get_snapshot(const Sim *sim, int p, long tick) {
    if (tick < 0) return &sim->init_state[p];
    const SimFighterState *s = &sim->snaps[p][(size_t)(tick % 256)];
    if (s->tick != tick) {
        /* ring wrapped / delay > 256 ticks: fall back to oldest available truth (init) */
        return &sim->init_state[p];
    }
    return s;
}
static SimFighterState perceived_state(const Sim *sim, int viewer, int subject) {
    if (sim->cfg.full_observation) return sim->fighter[subject];
    long want = sim->tick - 1 - down_ticks_for(sim, viewer);
    return *get_snapshot(sim, subject, want);
}
void sim_observe(const Sim *sim, int player_, SimObservation *obs) {
    memset(obs, 0, sizeof(*obs));
    obs->tick = sim->tick;
    obs->self = perceived_state(sim, player_, player_);
    obs->opp = perceived_state(sim, player_, 1 - player_);
    obs->client_yaw = sim->client_yaw[player_];
    obs->client_pitch = sim->client_pitch[player_];
    obs->client_attack_ticker = sim->client_ticker[player_];
    SimFighterState tmp = sim->fighter[player_];
    tmp.attack_ticker = sim->client_ticker[player_];
    obs->client_attack_scale = attack_scale_of(&tmp);
    obs->client_miss_time = sim->client_miss_time[player_];
    SimVec3 eye = sim_eye_pos(&obs->self);
    sim_compute_aim(eye, obs->client_yaw, obs->client_pitch, obs->opp.pos, &obs->aim);
    obs->up_ticks = up_ticks_for(sim, player_);
    obs->down_ticks = down_ticks_for(sim, player_);
    obs->self.attack_scale = attack_scale_of(&obs->self);
    obs->opp.attack_scale = attack_scale_of(&obs->opp);
}

/* ------------------------------------------------------------------ */
/* Knockback (LivingEntity.knockback)                                  */
/* ------------------------------------------------------------------ */
static void apply_knockback(Sim *sim, int victim_, double power, double xd, double zd, int attacker_, bool is_default) {
    SimFighterState *v = &sim->fighter[victim_];
    SimVec3 before = v->vel;
    power *= 1.0 - (double)MC_KNOCKBACK_RESIST;
    if (power <= 0.0) return;
    while (xd * xd + zd * zd < 1.0e-5) { /* vanilla degenerate-random reroll */
        xd = (rng_double(sim) - rng_double(sim)) * 0.01;
        zd = (rng_double(sim) - rng_double(sim)) * 0.01;
    }
    double len = sqrt(xd * xd + zd * zd);
    double dx = xd / len * power, dz = zd / len * power;
    double nvy = v->on_ground ? fmin(0.4, v->vel.y / 2.0 + power) : v->vel.y;
    v->vel.x = v->vel.x / 2.0 - dx;
    v->vel.y = nvy;
    v->vel.z = v->vel.z / 2.0 - dz;
    push_event(sim, SIM_EV_KNOCKBACK, victim_, attacker_, (float)power,
               is_default ? 0.0f : sim->fighter[attacker_].yaw, (float)before.x, (float)before.z, is_default ? 1 : 0);
    (void)before;
}
static void hurt_equipment(Sim *sim, int victim_, float raw_damage) {
    SimFighterState *v = &sim->fighter[victim_];
    int dmg = (int)(raw_damage / 4.0f); if (dmg < 1) dmg = 1; /* doHurtEquipment: max(1, (int)(damage/4)) (approx per-piece echo of vanilla loop) */
    for (int i = 0; i < 4; i++) {
        if (v->armor_durability[i] <= 0) continue;
        for (int k = 0; k < dmg; k++) /* Unbreaking III armor: p=4/20 per point */
            if (rng_double(sim) < 0.2) v->armor_durability[i]--;
    }
}
typedef enum { SRC_PLAYER, SRC_FALL, SRC_STARVE } DamageKind;

/* LivingEntity.actuallyHurt: armor absorb, then magic (protection) absorb.
 * Returns amount that reached health (before absorption empties, which is 0 here).
 * Damage-type tags (26.4 data/minecraft/tags/damage_type/): "fall" and
 * "starve" are in bypasses_armor (no armor absorb, no armor durability loss
 * via getDamageAfterArmorAbsorb's early return); bypasses_enchantments
 * contains only sonic_boom, so Protection EPF still reduces fall/starve. */
static float actually_hurt(Sim *sim, int victim_, float dmg, DamageKind kind, SimHitBreakdown *hb) {
    SimFighterState *v = &sim->fighter[victim_];
    float after_armor = dmg, after_magic = dmg;
    if (kind == SRC_PLAYER) {
        /* CombatRules.getDamageAfterAbsorb (no armor-effectiveness enchantments in this kit) */
        float toughness = 2.0f + toughness_of(v) / 4.0f;
        float real_armor = clampf(armor_value_of(v) - dmg / toughness, armor_value_of(v) * 0.2f, 20.0f);
        float frac = real_armor / MC_ARMOR_DIVIDER;
        after_armor = dmg * (1.0f - frac);
    }
    /* CombatRules.getDamageAfterMagicAbsorb */
    {
        float epf = clampf(epf_of(v), 0.0f, 20.0f);
        after_magic = after_armor * (1.0f - epf / MC_ARMOR_DIVIDER);
    }
    if (hb) { hb->after_armor = after_armor; hb->after_magic = after_magic; }
    float dealt = after_magic;
    if (dealt <= 0.0f) return 0.0f; /* Player.actuallyHurt returns before exhaustion at dmg==0 */
    if (kind == SRC_PLAYER) {
        /* Player.actuallyHurt: causeFoodExhaustion(source.getFoodExhaustion()) = 0.1 for player_attack
         * (fall/starve damage types carry exhaustion 0.0) */
        v->exhaustion = fminf(v->exhaustion + MC_FOOD_EXHAUSTION_HIT, 40.0f);
    }
    v->health -= dealt;
    if (v->health < 0.0f) v->health = 0.0f;
    return dealt;
}
static void check_death(Sim *sim, int victim_, int killer_) {
    SimFighterState *v = &sim->fighter[victim_];
    if (!v->dead && v->health <= 0.0f) {
        v->dead = true;
        sim->over = true;
        sim->winner = (killer_ >= 0 ? killer_ : 1 - victim_);
        sim->death_tick = sim->tick;
        push_event(sim, SIM_EV_DEATH, victim_, killer_, 0, 0, 0, 0, 0);
    }
}
/* LivingEntity.hurtServer (no blocking in this kit: blocked=false always).
 * Returns success (= !blocked). Fills hb when non-NULL (player attacks). */
static bool hurt_server(Sim *sim, int victim_, int attacker_, float damage, DamageKind kind, SimHitBreakdown *hb) {
    SimFighterState *v = &sim->fighter[victim_];
    if (v->dead || v->health <= 0.0f) return false;
    if (damage < 0.0f) damage = 0.0f;
    bool took_full = true;
    if ((float)v->damage_cooldown > 10.0f) {
        if (damage <= v->last_hurt) return false;
        float partial = damage - v->last_hurt;
        if (hb) { hb->health_before = v->health; hb->took_full_damage = false; }
        actually_hurt(sim, victim_, partial, kind, NULL);
        if (hb) hb->health_after = v->health;
        v->last_hurt = damage;
        took_full = false;
        if (kind == SRC_PLAYER) hurt_equipment(sim, victim_, partial); /* bypasses_armor types skip hurtArmor */
    } else {
        v->last_hurt = damage;
        v->damage_cooldown = MC_DAMAGE_COOLDOWN;
        v->hurt_time = MC_HURT_TIME;
        if (hb) { hb->health_before = v->health; hb->took_full_damage = true; }
        actually_hurt(sim, victim_, damage, kind, hb);
        if (hb) hb->health_after = v->health;
        if (kind == SRC_PLAYER) hurt_equipment(sim, victim_, damage);
    }
    if (took_full && kind == SRC_PLAYER && attacker_ >= 0) {
        /* dealDefaultKnockback: dir = sourcePos - victimPos, power 0.4 */
        SimFighterState *a = &sim->fighter[attacker_];
        if (hb) hb->vel_before_default = v->vel;
        apply_knockback(sim, victim_, MC_DEFAULT_KB, a->pos.x - v->pos.x, a->pos.z - v->pos.z, attacker_, true);
        if (hb) hb->vel_after_default = v->vel;
    }
    if (kind == SRC_PLAYER && attacker_ >= 0) sim->stats_damage_dealt[attacker_] += (hb ? (double)(hb->health_before - hb->health_after) : 0.0);
    return true;
}

/* Player.attack (server side) + Player.causeExtraKnockback. */
static void player_attack(Sim *sim, int attacker_, long issued_tick) {
    int victim_ = 1 - attacker_;
    SimFighterState *a = &sim->fighter[attacker_];
    SimFighterState *v = &sim->fighter[victim_];
    SimHitBreakdown *hb = &sim->last_hit[attacker_];
    memset(hb, 0, sizeof(*hb));
    hb->valid = true; hb->tick = sim->tick;
    if (v->dead || v->health <= 0) return;
    /* server range validation (handleAttack, already passed by caller) + cannotAttackWithItem:
     * sword has no MINIMUM_ATTACK_CHARGE component => always passes. */
    float base_attr = sword_alive(a) ? MC_SWORD_DAMAGE_ATTR : 1.0f;
    float enchanted = sword_alive(a) ? MC_SWORD_ENCHANTED_DAMAGE : base_attr;
    float scale = attack_scale_of(a);
    hb->attack_scale = scale;
    hb->magic_boost = scale * (enchanted - base_attr);
    float base = base_attr * (0.2f + scale * scale * 0.8f); /* baseDamageScaleFactor */
    hb->base_scaled = base;
    a->attack_ticker = 0; /* onAttack() -> resetOnlyAttackStrengthTicker, before damage */
    bool full = scale > 0.9f;
    hb->full_strength = full;
    bool kb_atk = a->sprinting && full;
    hb->knockback_attack = kb_atk;
    bool crit = full && v->health > 0 && a->fall_distance > 0.0 && !a->on_ground && !a->sprinting;
    hb->crit = crit;
    if (crit) base *= 1.5f;
    float total = base + hb->magic_boost;
    hb->total_damage = total;
    /* isSweepAttack flag (only logged; sweep has no extra targets in a 1v1) */
    double hspeed2 = a->vel.x * a->vel.x + a->vel.z * a->vel.z;
    double max_sweep = (double)(0.1f * (a->sprinting ? 1.3f : 1.0f)) * 2.5;
    hb->sweep = full && !crit && !kb_atk && a->on_ground && hspeed2 < max_sweep * max_sweep && sword_alive(a);
    hb->health_before = v->health; hb->health_after = v->health;
    hb->vel_before_default = v->vel; hb->vel_after_default = v->vel; hb->vel_after_extra = v->vel;
    bool was_hurt = hurt_server(sim, victim_, attacker_, total, SRC_PLAYER, hb);
    hb->was_hurt = was_hurt;
    /* sword durability: hurtEnemy, 1 point, Unbreaking III non-armor p=3/4 */
    if (was_hurt && a->sword_durability > 0 && rng_double(sim) < 0.75) a->sword_durability--;
    if (was_hurt) {
        sim->stats_hits[attacker_]++;
        if (crit) sim->stats_crits[attacker_]++;
        float extra_kb = MC_KB_ENCHANT_BONUS / 2.0f + (kb_atk ? MC_SPRINT_EXTRA_KB : 0.0f);
        hb->extra_kb_power = extra_kb;
        hb->default_kb_power = MC_DEFAULT_KB;
        if (extra_kb > 0.0f) {
            /* Player.causeExtraKnockback: dir from attacker YRot.
             * Observable gating: hurtServer only calls markHurt() (syncVelocity=true)
             * on a took-full-damage hit. causeExtraKnockback applies knockback() to the
             * server velocity either way, but the ClientboundSetEntityMotionPacket that
             * actually moves the victim's client is only sent when syncVelocity is set
             * (and the server then restores oldMovement). In this unified client-observable
             * model: partial-cooldown hits apply NO extra-KB movement to the victim. */
            if (hb->took_full_damage) {
                double rad = yaw_rad(a->yaw);
                apply_knockback(sim, victim_, extra_kb, (double)sim_mth_sin(rad), -(double)sim_mth_cos(rad), attacker_, false);
            } else {
                push_event(sim, SIM_EV_KNOCKBACK, victim_, attacker_, extra_kb, a->yaw, (float)v->vel.x, (float)v->vel.z, 2);
            }
            /* attacker side effects */
            a->vel.x *= 0.6; a->vel.z *= 0.6;
            if (a->sprinting) { a->sprinting = false; sim->srv_sprint_broken[attacker_] = true; push_event(sim, SIM_EV_SPRINT_OFF, attacker_, -1, 2, 0, 0, 0, 0); }
        } else {
            hb->vel_after_extra = v->vel;
        }
        if (hb->vel_after_extra.x == 0 && hb->vel_after_extra.y == 0 && hb->vel_after_extra.z == 0) hb->vel_after_extra = v->vel;
        else if (extra_kb > 0.0f) hb->vel_after_extra = v->vel;
        a->exhaustion = fminf(a->exhaustion + 0.1f, 40.0f); /* causeFoodExhaustion(0.1f) on landed attack */
        push_event(sim, SIM_EV_HIT, attacker_, victim_, (float)issued_tick, 0, 0, 0, 0);
        check_death(sim, victim_, attacker_);
    } else {
        sim->stats_blocked_by_cooldown[attacker_]++;
        push_event(sim, SIM_EV_HIT_NO_DAMAGE, attacker_, victim_, total, v->last_hurt, (float)v->damage_cooldown, (float)issued_tick, 0);
        hb->vel_after_extra = v->vel;
        hb->vel_after_default = v->vel;
    }
}

/* ------------------------------------------------------------------ */
/* Movement: LocalPlayer.applyInput + LivingEntity.aiStep/travelInAir */
/* ------------------------------------------------------------------ */
/* LocalPlayer.modifyInputSpeedForSquareMovement */
static void square_correct(float *x, float *y) {
    float len = sqrtf(*x * *x + *y * *y);
    if (len <= 0.0f) return;
    float dx = *x / len, dy = *y / len;
    float adx = fabsf(dx), ady = fabsf(dy);
    float tanv = ady > adx ? adx / ady : ady / adx;
    float dist_unit = sqrtf(1.0f + tanv * tanv);
    float modified_len = len * dist_unit; if (modified_len > 1.0f) modified_len = 1.0f;
    *x = dx * modified_len; *y = dy * modified_len;
}
static void server_tick_player(Sim *sim, int p) {
    SimFighterState *f = &sim->fighter[p];
    if (f->dead) return;
    SimInput keys = sim->srv_keys[p];
    /* ServerPlayer.tick + LivingEntity.baseTick counters */
    if (f->damage_cooldown > 0) f->damage_cooldown--;
    if (f->hurt_time > 0) f->hurt_time--;
    f->attack_ticker++; /* Player.tick */
    /* LivingEntity.tick deadband (PLAYER branch) */
    if (f->vel.x * f->vel.x + f->vel.z * f->vel.z < 9.0e-6) { f->vel.x = 0; f->vel.z = 0; }
    if (fabs(f->vel.y) < 0.003) f->vel.y = 0;
    /* --- sprint logic (LocalPlayer.aiStep, on delivered keys) --- */
    if (sim->srv_sprint_trigger[p] > 0) sim->srv_sprint_trigger[p]--;
    bool fwd_impulse = keys.forward && !keys.back;
    bool fwd_edge = fwd_impulse && !sim->prev_forward[p];
    sim->prev_forward[p] = fwd_impulse;
    if (keys.shift || keys.back) sim->srv_sprint_trigger[p] = 0;
    if (sim->srv_sprint_broken[p] && !keys.sprint && !fwd_impulse) sim->srv_sprint_broken[p] = false;
    bool can_sprint = f->food_level > 6 && !keys.shift; /* hasEnoughFood (>6) && !isMovingSlowly(shift) */
    if (!f->sprinting && fwd_impulse && can_sprint && !sim->srv_sprint_broken[p]) {
        if (keys.sprint) { f->sprinting = true; push_event(sim, SIM_EV_SPRINT_ON, p, -1, 1, 0, 0, 0, 0); }
        else if (fwd_edge) {
            if (sim->srv_sprint_trigger[p] > 0) { f->sprinting = true; push_event(sim, SIM_EV_SPRINT_ON, p, -1, 0, 0, 0, 0, 0); }
            else sim->srv_sprint_trigger[p] = MC_SPRINT_WINDOW;
        }
    }
    if (f->sprinting) {
        if (!can_sprint || !fwd_impulse) { f->sprinting = false; push_event(sim, SIM_EV_SPRINT_OFF, p, -1, 0, 0, 0, 0, 0); }
    }
    /* --- jump (LivingEntity.aiStep) --- */
    if (f->no_jump_delay > 0) f->no_jump_delay--;
    bool jumping = keys.jump;
    if (jumping) {
        if (f->on_ground && f->no_jump_delay == 0) {
            float jp = MC_JUMP_STRENGTH;
            if (jp > 1.0e-5f) {
                f->vel.y = fmax((double)jp, f->vel.y);
                if (f->sprinting) {
                    double rad = yaw_rad(f->yaw);
                    f->vel.x += -(double)sim_mth_sin(rad) * 0.2;
                    f->vel.z += (double)sim_mth_cos(rad) * 0.2;
                }
            }
            f->no_jump_delay = 10;
        }
    } else {
        f->no_jump_delay = 0;
    }
    /* --- applyInput --- */
    float mx = 0.0f, my = 0.0f;
    if (keys.left && !keys.right) mx = 1.0f; else if (keys.right && !keys.left) mx = -1.0f;
    if (keys.forward && !keys.back) my = 1.0f; else if (keys.back && !keys.forward) my = -1.0f;
    {
        float len = sqrtf(mx * mx + my * my);
        if (len > 0.0f) { mx /= len; my /= len; } /* Vec2.normalized */
    }
    mx *= 0.98f; my *= 0.98f;                     /* modifyInput scale */
    if (keys.shift) { mx *= 0.3f; my *= 0.3f; }    /* SNEAKING_SPEED attr 0.3 (isMovingSlowly) */
    square_correct(&mx, &my);
    float xxa = mx, zza = my;
    /* --- travelInAir --- */
    bool was_ground = f->on_ground;
    float block_friction = was_ground ? MC_GROUND_FRICTION : 1.0f;
    float speed_attr = MC_BASE_MOVEMENT_SPEED * (f->sprinting ? 1.3f : 1.0f);
    float travel_speed;
    if (was_ground) travel_speed = (block_friction > 0.6f) ? speed_attr * (0.21600002f / (block_friction * block_friction * block_friction)) : speed_attr;
    else travel_speed = f->sprinting ? MC_AIR_CONTROL_SPRINT : MC_AIR_CONTROL_WALK;
    /* Entity.getInputVector */
    {
        double len2 = (double)xxa * xxa + (double)zza * zza;
        if (len2 >= 1.0e-7) {
            double mvx = xxa, mvz = zza;
            if (len2 > 1.0) { double inv = 1.0 / sqrt(len2); mvx *= inv; mvz *= inv; }
            mvx *= travel_speed; mvz *= travel_speed;
            double rad = yaw_rad(f->yaw);
            double sn = sim_mth_sin(rad), cs = sim_mth_cos(rad);
            /* NOTE: yaw_rad returns double((float)(yaw*PI/180)); Mth.sin takes that double. */
            f->vel.x += mvx * cs - mvz * sn;
            f->vel.z += mvz * cs + mvx * sn;
        }
    }
    /* move(SELF, delta) against flat ground y=0.
     * Fall distance accumulates the ACTUAL downward travel (Entity.move ->
     * updateFallDistanceAndCheckFallDamage with the post-collision delta),
     * not the intended velocity when the ground clips the move. */
    {
        double old_y = f->pos.y;
        double new_y = old_y + f->vel.y;
        f->pos.x += f->vel.x; f->pos.z += f->vel.z;
        if (new_y <= 0.0) {
            if (old_y > 0.0) f->fall_distance += old_y; /* travelled exactly to the ground plane */
            f->pos.y = 0.0;
        } else {
            if (f->vel.y < 0) f->fall_distance += -f->vel.y;
            f->pos.y = new_y;
        }
    }
    if (f->pos.y <= 0.0) {
        f->pos.y = 0.0;
        if (!was_ground && f->fall_distance > 0.0) {
            int fdmg = (int)floor((f->fall_distance + 1.0e-6 - (double)MC_SAFE_FALL_DIST) * 1.0 * 1.0);
            if (fdmg > 0) {
                float hb_hp_before = f->health;
                hurt_server(sim, p, -1, (float)fdmg, SRC_FALL, NULL);
                sim->stats_fall_damage_taken[p] += (double)(hb_hp_before - f->health);
                push_event(sim, SIM_EV_FALL_DAMAGE, p, -1, (float)fdmg, (float)f->fall_distance, f->health, 0, 0);
                check_death(sim, p, 1 - p);
            }
        }
        f->fall_distance = 0.0;
        f->vel.y = 0.0;
        f->on_ground = true;
    } else {
        f->on_ground = false;
    }
    /* gravity + drag (travelInAir tail) */
    {
        double my2 = f->vel.y - (double)MC_GRAVITY;
        double hf = (double)block_friction * (double)MC_AIR_DRAG;
        f->vel.x *= hf; f->vel.z *= hf;
        f->vel.y = my2 * (double)MC_VERT_DRAG;
    }
    /* --- food tick (FoodData.tick, natural regen on, NORMAL assumed) --- */
    {
        if (f->exhaustion > 4.0f) {
            f->exhaustion -= 4.0f;
            if (f->saturation > 0.0f) f->saturation = fmaxf(f->saturation - 1.0f, 0.0f);
            else if (f->food_level > 0) f->food_level--;
        }
        /* sprinting itself adds no exhaustion in 26.4 (only attacks/damage/regen do) */
        if (f->saturation > 0.0f && f->food_level >= 20 && f->health > 0 && f->health < MC_MAX_HEALTH) {
            f->food_tick_timer++;
            if (f->food_tick_timer >= 10) {
                float spent = fminf(f->saturation, 6.0f);
                float heal = spent / 6.0f;
                f->health = fminf(f->health + heal, MC_MAX_HEALTH);
                f->exhaustion = fminf(f->exhaustion + spent, 40.0f);
                f->food_tick_timer = 0;
                push_event(sim, SIM_EV_REGEN, p, -1, heal, spent, f->health, (float)f->saturation, 0);
            }
        } else if (f->food_level >= 18 && f->health > 0 && f->health < MC_MAX_HEALTH) {
            f->food_tick_timer++;
            if (f->food_tick_timer >= 80) {
                f->health = fminf(f->health + 1.0f, MC_MAX_HEALTH);
                f->exhaustion = fminf(f->exhaustion + 6.0f, 40.0f);
                f->food_tick_timer = 0;
                push_event(sim, SIM_EV_REGEN, p, -1, 1.0f, 6.0f, f->health, (float)f->saturation, 0);
            }
        } else if (f->food_level <= 0) {
            f->food_tick_timer++;
            if (f->food_tick_timer >= 80) {
                if (f->health > 10.0f) { /* NORMAL difficulty starve floor at 10 */
                    f->health = fmaxf(f->health - 1.0f, 0.0f);
                    check_death(sim, p, 1 - p);
                }
                f->food_tick_timer = 0;
            }
        } else {
            f->food_tick_timer = 0;
        }
    }
    f->attack_scale = attack_scale_of(f);
}

/* ------------------------------------------------------------------ */
/* Lag queues (FIFO per player - TCP order preserved despite jitter)  */
/* ------------------------------------------------------------------ */
static int packet_delay_ticks(Sim *sim, int p, bool up) {
    /* Uplink only (downlink is analytic, see down_ticks_at). Sub-tick
     * latencies (e.g. 5-15 ms one-way from a 10-30 ms RTT) are realized
     * with a fractional accumulator: delay = floor(carry + ms/50), carry
     * keeps the remainder. Mean delay is exactly ms/50 ticks; a 12 ms
     * uplink slips +1 tick roughly every fourth packet instead of
     * rounding to a constant 0. Deterministic given the config hash RNG. */
    (void)up;
    int jit = sim->cfg.jitter_ms[p];
    double ms = (double)sim->cfg.up_ms[p];
    if (sim->lag_walk_active[p]) {
        /* Bounded random walk: <=0.5 ms step per packet, hard-clamped to
         * ±ping_walk_bound_ms of base (default ±2.5 => <=5 ms total range
         * within the match). Replaces independent per-packet jitter. */
        double bound = sim->cfg.ping_walk_bound_ms;
        sim->lag_walk_ms[p] += (rng_double(sim) * 2.0 - 1.0) * 0.5;
        if (sim->lag_walk_ms[p] > bound) sim->lag_walk_ms[p] = bound;
        if (sim->lag_walk_ms[p] < -bound) sim->lag_walk_ms[p] = -bound;
        ms += sim->lag_walk_ms[p];
    } else if (jit > 0) {
        ms += (rng_double(sim) * 2.0 - 1.0) * (double)jit;
    }
    if (ms < 0) ms = 0;
    sim->frac_acc[p] += ms / 50.0;
    int ticks = (int)floor(sim->frac_acc[p]);
    sim->frac_acc[p] -= (double)ticks;
    return ticks;
}
static void enqueue_packet(Sim *sim, int p, bool is_attack, const SimInput *in) {
    static const int QN = 4096;
    int tail = sim->q_up_tail[p];
    SimPacket *pkt = &sim->queue_up[p][tail % QN];
    sim->q_up_tail[p]++;
    long arrival = sim->tick + packet_delay_ticks(sim, p, true);
    /* FIFO: never arrive before the previous packet from this player */
    int prev_tail = tail - 1;
    if (prev_tail >= sim->q_up_head[p]) {
        long prev_arr = sim->queue_up[p][prev_tail % QN].arrival_tick;
        if (arrival < prev_arr) arrival = prev_arr;
    }
    pkt->arrival_tick = arrival;
    pkt->issued_tick = sim->tick;
    pkt->seq = sim->packet_seq++;
    pkt->is_attack = is_attack;
    pkt->input = in ? *in : sim_input_default();
}

/* ------------------------------------------------------------------ */
/* Client stage (Minecraft.startAttack + MultiPlayerGameMode.attack)   */
/* ------------------------------------------------------------------ */
static void apply_client_turn(Sim *sim, int p, double dx_counts, double dy_counts) {
    float per = sim_yaw_per_count(sim->cfg.sens[p]);
    float dyaw = (float)((double)per * dx_counts);
    float dpitch = (float)((double)per * dy_counts);
    sim->client_yaw[p] += dyaw;
    sim->client_pitch[p] = clampf(sim->client_pitch[p] + dpitch, -90.0f, 90.0f);
}
static void client_stage(Sim *sim, int p, const SimInput *in) {
    /* turn first (MouseHandler runs before keybinds/attack in a client tick) */
    apply_client_turn(sim, p, in->mouse_dx, in->mouse_dy);
    sim->dbg_client_scale[p] = clampf(((float)sim->client_ticker[p] + 0.5f) / MC_ATTACK_DELAY_TICKS, 0.0f, 1.0f);
    if (!in->attack) return;
    if (sim->client_miss_time[p] > 0) {
        push_event(sim, SIM_EV_CLIENT_SUPPRESSED, p, 1 - p, (float)sim->client_miss_time[p], 0, 0, 0, 0);
        return;
    }
    /* Client phase runs AFTER this tick's movement (LocalPlayer tick moves,
     * then Minecraft.handleKeybinds/startAttack picks with the post-move eye).
     * Own eye = post-move own position (the client's predicted self). The
     * opponent is the downlink-delayed perceived snapshot (remote-player
     * interpolation target), exactly the asymmetry a real client raycasts with. */
    SimFighterState self_now = sim->fighter[p];
    SimFighterState opp_p = perceived_state(sim, p, 1 - p);
    SimVec3 eye = sim_eye_pos(&self_now);
    SimVec3 dir; sim_vec_look(sim->client_yaw[p], sim->client_pitch[p], &dir);
    SimVec3 hit_pt; double hit_dist = sim_raycast_player(eye, dir, opp_p.pos, &hit_pt);
    double dist_aabb = sim_dist_to_player_aabb(eye, opp_p.pos);
    double ground_dist = -1.0;
    if (dir.y < -1e-12 && eye.y > 0.0) {
        double s = (0.0 - eye.y) / dir.y;
        if (s >= 0.0 && s <= 4.5) ground_dist = s;
    }
    bool in_filter = (hit_dist >= 0.0 && hit_dist < (double)MC_ENTITY_RANGE);
    bool ground_first = (ground_dist >= 0.0 && (hit_dist < 0.0 || ground_dist < hit_dist));
    if (in_filter && !ground_first) {
        int ticker_before = sim->client_ticker[p];
        SimInput empty = sim_input_default();
        enqueue_packet(sim, p, true, &empty);
        sim->client_ticker[p] = 0; /* MultiPlayerGameMode.attack resets (client) */
        sim->stats_swings[p]++;
        push_event(sim, SIM_EV_CLIENT_HIT, p, 1 - p, (float)ticker_before, sim->dbg_client_scale[p], (float)dist_aabb, (float)hit_dist, 0);
    } else if (ground_first) {
        /* BLOCK hit on ground: swing only. No attack packet, ticker NOT reset, no missTime. */
        sim->stats_swings[p]++;
        push_event(sim, SIM_EV_CLIENT_BLOCK, p, 1 - p, (float)ground_dist, (float)hit_dist, 0, 0, 0);
    } else {
        sim->client_miss_time[p] = 10; /* Minecraft.startAttack MISS case (survival has missTime) */
        sim->client_ticker[p] = 0;
        sim->stats_swings[p]++;
        sim->stats_whiffs[p]++;
        SimAim aim; sim_compute_aim(eye, sim->client_yaw[p], sim->client_pitch[p], opp_p.pos, &aim);
        push_event(sim, SIM_EV_CLIENT_MISS, p, 1 - p, (float)sim->client_ticker[p], sim->dbg_client_scale[p], aim.yaw_err_closest, aim.pitch_err_closest, 0);
    }
}

/* ------------------------------------------------------------------ */
/* Server delivery of due packets for player p                        */
/* ------------------------------------------------------------------ */
static void deliver_packets(Sim *sim, int p, double *applied_dx, double *applied_dy) {
    static const int QN = 4096;
    while (sim->q_up_head[p] < sim->q_up_tail[p]) {
        SimPacket *pkt = &sim->queue_up[p][sim->q_up_head[p] % QN];
        if (pkt->arrival_tick > sim->tick) break;
        sim->q_up_head[p]++;
        if (!pkt->is_attack) {
            /* rotation + keys ride together (move/player-input packets) */
            sim->srv_keys[p] = pkt->input;
            float per = sim_yaw_per_count(sim->cfg.sens[p]);
            sim->fighter[p].yaw += (float)((double)per * pkt->input.mouse_dx);
            sim->fighter[p].pitch = clampf(sim->fighter[p].pitch + (float)((double)per * pkt->input.mouse_dy), -90.0f, 90.0f);
            *applied_dx += pkt->input.mouse_dx;
            *applied_dy += pkt->input.mouse_dy;
        } else {
            int opp = 1 - p;
            SimVec3 eye = sim_eye_pos(&sim->fighter[p]);
            double d_aabb = sim_dist_to_player_aabb(eye, sim->fighter[opp].pos);
            /* handleAttack: isWithinAttackRange(item, bounds, 3.0):
             * maxReach = 3.0 (ENTITY_INTERACTION_RANGE) + 0 margin + 3.0 buffer = 6.0 (eye->AABB) */
            if (d_aabb > 6.0) {
                sim->stats_server_rejected[p]++;
                push_event(sim, SIM_EV_SERVER_REJECT_RANGE, p, opp, (float)d_aabb, 6.0f, (float)pkt->issued_tick, 0, 0);
            } else {
                player_attack(sim, p, pkt->issued_tick);
            }
        }
        /* NB: keep delivering even if someone died this tick - vanilla
         * processes every packet queued for the tick the same way. */
    }
}

/* ------------------------------------------------------------------ */
/* Per-tick log line                                                   */
/* ------------------------------------------------------------------ */
static int keys_mask(const SimInput *in) {
    int m = 0;
    if (in->forward) m |= 1; if (in->back) m |= 2; if (in->left) m |= 4; if (in->right) m |= 8;
    if (in->jump) m |= 16; if (in->sprint) m |= 32; if (in->shift) m |= 64;
    return m;
}
static void log_tick_player(Sim *sim, int p, const SimInput *issued, double srv_dx, double srv_dy) {
    if (!sim->log) return;
    const SimFighterState *f = &sim->fighter[p];
    SimFighterState opp_p = perceived_state(sim, p, 1 - p);
    /* AIM eye = post-move own eye, matching the client raycast actually performed this tick */
    SimVec3 eye = sim_eye_pos(f);
    SimAim aim; sim_compute_aim(eye, sim->client_yaw[p], sim->client_pitch[p], opp_p.pos, &aim);
    SimInput srv = sim->srv_keys[p];
    fprintf(sim->log,
        "T %ld P%d IN keys=%d atk=%d mdx=%.17g mdy=%.17g | SRV keys=%d mdx=%.17g mdy=%.17g | "
        "ST x=%.17g y=%.17g z=%.17g vx=%.17g vy=%.17g vz=%.17g yaw=%.9g pitch=%.9g ground=%d sprint=%d hp=%.9g food=%d sat=%.9g exh=%.9g ticker=%d scale=%.9g dmgcd=%d hurttime=%d nojump=%d fall=%.9g sworddur=%d armordur=%d,%d,%d,%d | "
        "AIM yawC=%.9g pitchC=%.9g errYawC=%.9g errPitchC=%.9g angleErrC=%.9g yawCl=%.9g pitchCl=%.9g errYawCl=%.9g errPitchCl=%.9g angleErrCl=%.9g distCenter=%.9g distAABB=%.9g crosshair=%d hitDist=%.9g oppPerc={%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%ld} client={%.9g,%.9g,%d,%.9g,%d}\n",
        sim->tick, p, keys_mask(issued), issued->attack ? 1 : 0, issued->mouse_dx, issued->mouse_dy,
        keys_mask(&srv), srv_dx, srv_dy,
        f->pos.x, f->pos.y, f->pos.z, f->vel.x, f->vel.y, f->vel.z, (double)f->yaw, (double)f->pitch,
        (int)f->on_ground, (int)f->sprinting, (double)f->health, f->food_level, (double)f->saturation, (double)f->exhaustion,
        f->attack_ticker, (double)f->attack_scale, f->damage_cooldown, f->hurt_time, f->no_jump_delay, f->fall_distance,
        f->sword_durability, f->armor_durability[0], f->armor_durability[1], f->armor_durability[2], f->armor_durability[3],
        (double)aim.yaw_to_center, (double)aim.pitch_to_center, (double)aim.yaw_err_center, (double)aim.pitch_err_center, (double)aim.angle_err_center,
        (double)aim.yaw_to_closest, (double)aim.pitch_to_closest, (double)aim.yaw_err_closest, (double)aim.pitch_err_closest, (double)aim.angle_err_closest,
        aim.dist_eye_to_center, aim.dist_eye_to_aabb, (int)aim.crosshair_on_target, aim.hit_dist,
        opp_p.pos.x, opp_p.pos.y, opp_p.pos.z, opp_p.vel.x, opp_p.vel.y, opp_p.vel.z, (double)opp_p.yaw, (double)opp_p.pitch, (double)opp_p.health, opp_p.tick,
        (double)sim->client_yaw[p], (double)sim->client_pitch[p], sim->client_ticker[p], (double)sim->dbg_client_scale[p], sim->client_miss_time[p]);
    fflush(sim->log);
}
static void log_summary(Sim *sim) {
    if (!sim->log) return;
    fprintf(sim->log, "# SUMMARY winner=%d death_tick=%ld total_ticks=%ld\n", sim->winner, sim->death_tick, sim->tick);
    for (int p = 0; p < 2; p++) {
        fprintf(sim->log, "# P%d stats hits=%ld crits=%ld whiffs=%ld swings=%ld server_rejected=%ld blocked_by_cooldown=%ld damage_dealt=%.6f fall_taken=%.4f final_hp=%.4f sword_dur=%d armor_dur=%d,%d,%d,%d food=%d sat=%.4f\n",
                p, sim->stats_hits[p], sim->stats_crits[p], sim->stats_whiffs[p], sim->stats_swings[p],
                sim->stats_server_rejected[p], sim->stats_blocked_by_cooldown[p], sim->stats_damage_dealt[p],
                sim->stats_fall_damage_taken[p], (double)sim->fighter[p].health, sim->fighter[p].sword_durability,
                sim->fighter[p].armor_durability[0], sim->fighter[p].armor_durability[1], sim->fighter[p].armor_durability[2], sim->fighter[p].armor_durability[3],
                sim->fighter[p].food_level, (double)sim->fighter[p].saturation);
    }
    fflush(sim->log);
}

/* ------------------------------------------------------------------ */
/* sim_step                                                            */
/* ------------------------------------------------------------------ */
int sim_step(Sim *sim, const SimInput in0, const SimInput in1) {
    if (!sim || sim->over) return 0;
    if (sim->cfg.max_ticks > 0 && sim->tick >= sim->cfg.max_ticks) { sim->over = true; return 0; }
    sim->event_count = 0;
    SimInput issued[2] = { in0, in1 };
    double applied_dx[2] = { 0, 0 }, applied_dy[2] = { 0, 0 };
    /* Phase order mirrors the real client/server split:
     *  A. enqueue this tick's input packets (keys+rotation ride together);
     *  B. server delivery at tick start: due packets in FIFO order —
     *     turns/keys applied, attack packets resolved (handleAttack);
     *  C. entity movement ticks (the client's LocalPlayer movement, which
     *     is what actually drives positions in 26.4);
     *  D. client attack phase: turn applied instantly, raycast from the
     *     post-move eye vs the perceived opponent, attack packet queued
     *     behind the input packet (FIFO). At 0 ping it therefore resolves
     *     at the next tick's phase B, like a dedicated server processing
     *     the packet at tick start. */
    for (int p = 0; p < 2; p++) enqueue_packet(sim, p, false, &issued[p]);
    for (int p = 0; p < 2; p++) deliver_packets(sim, p, &applied_dx[p], &applied_dy[p]);
    /* server entity ticks */
    for (int p = 0; p < 2 && !sim->over; p++) server_tick_player(sim, p);
    if (!sim->over) {
        /* player-player AABB push-apart (positional; vanilla pushes via velocity - see README) */
        SimFighterState *a = &sim->fighter[0], *b = &sim->fighter[1];
        double dx = b->pos.x - a->pos.x, dz = b->pos.z - a->pos.z;
        double overlap_x = 0.6 - fabs(dx), overlap_z = 0.6 - fabs(dz);
        double y_overlap = (a->pos.y < b->pos.y + 1.8 && b->pos.y < a->pos.y + 1.8) ? 1.0 : 0.0;
        if (y_overlap > 0 && overlap_x > 0 && overlap_z > 0) {
            if (overlap_x < overlap_z) {
                double push = overlap_x * 0.5 * (dx >= 0 ? 1.0 : -1.0);
                a->pos.x -= push; b->pos.x += push;
            } else {
                double push = overlap_z * 0.5 * (dz >= 0 ? 1.0 : -1.0);
                a->pos.z -= push; b->pos.z += push;
            }
        }
    }
    /* Phase D: client attack (post-move raycast). Skipped if the match ended
     * during this tick's server delivery. */
    if (!sim->over) {
        for (int p = 0; p < 2; p++) client_stage(sim, p, &issued[p]);
    }
    /* client tickers / missTime advance at end of client tick */
    for (int p = 0; p < 2; p++) {
        sim->client_ticker[p]++;
        if (sim->client_miss_time[p] > 0) sim->client_miss_time[p]--;
    }
    /* snapshot end-of-tick authoritative state */
    for (int p = 0; p < 2; p++) {
        sim->fighter[p].tick = sim->tick;
        sim->fighter[p].attack_scale = attack_scale_of(&sim->fighter[p]);
        sim->snaps[p][(size_t)(sim->tick % 256)] = sim->fighter[p];
    }
    for (int p = 0; p < 2; p++) log_tick_player(sim, p, &issued[p], applied_dx[p], applied_dy[p]);
    sim->tick++;
    if (sim->over) log_summary(sim);
    return sim->event_count;
}

int sim_run_match(Sim *sim, SimBotFn bot0, void *ctx0, SimBotFn bot1, void *ctx1, long max_ticks) {
    long limit = max_ticks > 0 ? max_ticks : (sim->cfg.max_ticks > 0 ? sim->cfg.max_ticks : 20L * 60 * 30);
    while (!sim->over && sim->tick < limit) {
        SimObservation o0, o1;
        SimInput i0 = sim_input_default(), i1 = sim_input_default();
        sim_observe(sim, 0, &o0);
        sim_observe(sim, 1, &o1);
        if (bot0) bot0(&o0, &i0, ctx0);
        if (bot1) bot1(&o1, &i1, ctx1);
        sim_step(sim, i0, i1);
    }
    return sim->winner;
}
