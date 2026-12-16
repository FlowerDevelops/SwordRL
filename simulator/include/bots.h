/*
 * bots.h - demo RL-style controllers for swordsim.
 *
 * A bot is just a SimBotFn: it reads a SimObservation (delayed/perceived
 * state, like a real client) and writes a SimInput whose aim is expressed
 * as RAW MOUSE COUNTS (mouse_dx/mouse_dy per tick), converted with the
 * exact vanilla MouseHandler/Entity.turn formula. That is the interface
 * ML anticheats actually inspect (per-tick angular deltas), so policies
 * trained here learn in the same action space a real client produces.
 */
#ifndef BOTS_H
#define BOTS_H

#include "swordsim.h"

typedef struct {
    float sens;               /* must match SimConfig.sens[player] */
    float aim_noise_deg;      /* std-ish gaussian noise added to desired turn (deg/tick) */
    float aim_center_height;  /* aim at opp pos.y + this (0.9 = hitbox middle) */
    float lead_factor;        /* 0..1 x perceived opponent velocity x (up+1 ticks) */
    int reaction_ticks;       /* extra ticks the bot's aim target lags observations */
    float preferred_eye_dist; /* desired eye->AABB distance while fighting */
    float attack_scale_min;   /* client attack scale needed before swinging */
    float crit_jump_prob;     /* per in-range tick chance to release sprint + jump for a crit */
    float strafe_switch_prob; /* per tick chance to flip strafe direction */
    bool quantize_counts;     /* round mouse counts to integers (physical mouse) */
    uint64_t seed;
} BotParams;

typedef struct {
    BotParams prm;
    uint64_t rng;
    SimVec3 hist_pos[128];
    SimVec3 hist_vel[128];
    long hist_tick[128];
    int hist_n;
    int strafe_dir; /* +1 left, -1 right */
    int crit_timer; /* ticks remaining of a latched crit-jump (sprint released) */
    float prev_hp;
    bool init_done;
} Bot;

void bot_init(Bot *bot, const BotParams *prm);
BotParams bot_params_default(uint64_t seed, float sens);
/* skill in [0,1]: 0 = sloppy/slow, 1 = sharp/fast. */
BotParams bot_params_for_skill(uint64_t seed, float sens, float skill);
void bot_tick(const SimObservation *obs, SimInput *in, void *ctx);

#endif /* BOTS_H */
