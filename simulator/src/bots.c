/* bots.c - see include/bots.h. Deterministic (own xorshift RNG). */
#include "bots.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static uint64_t bot_rng_next(Bot *b) {
    uint64_t x = b->rng;
    if (x == 0) x = 0xA0761D6478BD642FULL;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    b->rng = x;
    return x * 0x2545F4914F6CDD1DULL;
}
static double bot_rand(Bot *b) { return (double)(bot_rng_next(b) >> 11) * (1.0 / 9007199254740992.0); }
static float bot_gauss_deg(Bot *b, float sigma) {
    if (sigma <= 0.0f) return 0.0f;
    float u = (float)(bot_rand(b) + bot_rand(b) + bot_rand(b)); /* 0..3, mean 1.5 */
    return (u - 1.5f) * sigma * 1.414f;
}

BotParams bot_params_default(uint64_t seed, float sens) {
    BotParams p;
    memset(&p, 0, sizeof(p));
    p.sens = sens;
    p.aim_noise_deg = 1.2f;
    p.aim_center_height = 0.9f;
    p.lead_factor = 0.6f;
    p.reaction_ticks = 2;
    p.preferred_eye_dist = 2.3f;
    p.attack_scale_min = 0.92f;
    p.crit_jump_prob = 0.25f;
    p.strafe_switch_prob = 0.01f;
    p.quantize_counts = true;
    p.seed = seed;
    return p;
}
static float lerp(float a, float b, float t) { return a + (b - a) * t; }
BotParams bot_params_for_skill(uint64_t seed, float sens, float skill) {
    if (skill < 0) skill = 0; if (skill > 1) skill = 1;
    BotParams p = bot_params_default(seed, sens);
    p.aim_noise_deg = lerp(3.2f, 0.35f, skill);
    p.reaction_ticks = (int)lroundf(lerp(6.0f, 0.0f, skill));
    p.lead_factor = lerp(0.2f, 0.9f, skill);
    p.attack_scale_min = lerp(0.85f, 0.985f, skill);
    p.crit_jump_prob = lerp(0.05f, 0.55f, skill);
    p.preferred_eye_dist = lerp(2.0f, 2.55f, skill);
    return p;
}
void bot_init(Bot *bot, const BotParams *params) {
    memset(bot, 0, sizeof(*bot));
    bot->prm = *params;
    bot->rng = params->seed ? params->seed : 0xA0761D6478BD642FULL;
    bot->strafe_dir = 1;
    bot->prev_hp = 20.0f;
    bot->init_done = true;
}

void bot_tick(const SimObservation *obs, SimInput *in, void *ctx) {
    Bot *b = (Bot *)ctx;
    *in = sim_input_default();
    if (!b->init_done) bot_init(b, &b->prm);
    /* --- observation history for reaction delay --- */
    int slot = (int)(obs->tick % 128); if (slot < 0) slot += 128;
    b->hist_pos[slot] = obs->opp.pos;
    b->hist_vel[slot] = obs->opp.vel;
    b->hist_tick[slot] = obs->opp.tick;
    b->hist_n++;
    SimVec3 targ_pos = obs->opp.pos, targ_vel = obs->opp.vel;
    if (b->prm.reaction_ticks > 0) {
        long want = obs->opp.tick - b->prm.reaction_ticks;
        for (int k = 0; k < 128; k++) {
            if (b->hist_tick[k] == want) { targ_pos = b->hist_pos[k]; targ_vel = b->hist_vel[k]; break; }
        }
    }
    /* took damage? (perceived hp dropped) -> maybe flip strafe */
    if (obs->self.health < b->prev_hp - 0.001f && bot_rand(b) < 0.5) b->strafe_dir = -b->strafe_dir;
    b->prev_hp = obs->self.health;
    if (bot_rand(b) < b->prm.strafe_switch_prob) b->strafe_dir = -b->strafe_dir;

    /* --- aim: desired turn toward (led) target, in raw mouse counts --- */
    double lead_ticks = (double)(obs->up_ticks + 1) * (double)b->prm.lead_factor;
    SimVec3 aim_feet = { targ_pos.x + targ_vel.x * lead_ticks,
                         targ_pos.y + b->prm.aim_center_height - 0.9,
                         targ_pos.z + targ_vel.z * lead_ticks };
    /* The engine raycasts from the POST-move eye (client phase after movement);
     * estimate it as last snapshot pos + vel (one tick of own motion). */
    SimVec3 eye = sim_eye_pos(&obs->self);
    eye.x += obs->self.vel.x; eye.y += obs->self.vel.y; eye.z += obs->self.vel.z;
    SimAim aim;
    sim_compute_aim(eye, obs->client_yaw, obs->client_pitch, aim_feet, &aim);
    float dyaw = aim.yaw_err_center + bot_gauss_deg(b, b->prm.aim_noise_deg);
    float dpitch = aim.pitch_err_center + bot_gauss_deg(b, b->prm.aim_noise_deg * 0.6f);
    double dxc, dyc;
    sim_look_delta_to_counts(b->prm.sens, dyaw, dpitch, &dxc, &dyc);
    if (b->prm.quantize_counts) { dxc = round(dxc); dyc = round(dyc); }
    in->mouse_dx = dxc; in->mouse_dy = dyc;
    /* predicted post-turn aim (what the client raycast will see this tick) */
    float pred_yaw = obs->client_yaw + (float)(dxc * sim_yaw_per_count(b->prm.sens));
    float pred_pitch = obs->client_pitch + (float)(dyc * sim_pitch_per_count(b->prm.sens));
    SimAim pred;
    sim_compute_aim(eye, pred_yaw, pred_pitch, obs->opp.pos, &pred);

    /* --- movement keys --- */
    double dist = pred.dist_eye_to_aabb;
    bool in_range = dist < 2.95;
    if (dist > b->prm.preferred_eye_dist + 0.35) in->forward = true;
    else if (dist < b->prm.preferred_eye_dist - 0.45 && obs->client_attack_scale < 0.9f) in->back = true;
    if (dist < 4.5) {
        if (b->strafe_dir > 0) in->left = true; else in->right = true;
        if (!in->forward && !in->back && bot_rand(b) < 0.3) in->forward = true;
    }
    /* sprint: chasing, or fighting (sprint hits carry extra knockback;
     * crit jumps below release it). Never sprint backwards. */
    /* Crits need: full charge, falling (fallDistance>0), NOT sprinting.
     * Latch the attempt: release sprint and jump, stay off sprint until the
     * falling window passes (~14 ticks covers jump rise+fall to attack height). */
    if (b->crit_timer == 0 && in_range && obs->client_attack_scale > 0.8f && obs->self.on_ground &&
        bot_rand(b) < b->prm.crit_jump_prob * 0.10) {
        b->crit_timer = 14;
    }
    if (b->crit_timer > 0) {
        b->crit_timer--;
        if (obs->self.on_ground) in->jump = true;
        /* sprint key deliberately off while crit_timer runs */
    }
    else if (in->forward) in->sprint = true;
    /* --- attack --- */
    if (obs->client_miss_time == 0 && obs->client_attack_scale >= b->prm.attack_scale_min &&
        pred.crosshair_on_target) {
        /* during a latched crit-jump, hold the swing until actually falling */
        if (!(b->crit_timer > 0 && obs->self.fall_distance <= 0.0))
            in->attack = true;
    }
}
