#include <math.h>
#include "combo.h"
#include "swordsim.h"

int grade_aim(SimObservation obs);
int grade_combo(ComboState *combo, SimObservation obs);
int grade_hit(Sim *sim, SimObservation obs);

static int did_hit(const Sim *sim, int player) {
    for (int i = 0; i < sim->event_count; i++) {
        const SimEvent *e = &sim->events[i];

        if (e->type == SIM_EV_HIT && e->player == player)
            return 1;
    }
    return 0;
}

void set_score(int *score, ComboState *combo, SimObservation obs, Sim *sim)
{
    *score = grade_aim(obs) + grade_combo(combo, obs) + grade_hit(sim, obs);
}

int grade_aim(SimObservation obs)
{
    float yaw_error = fabsf(obs.aim.yaw_err_center);
    float pitch_error = fabsf(obs.aim.pitch_err_center);

    if (!obs.aim.crosshair_on_target)
        return 0;

    float error = fmaxf(yaw_error, pitch_error);

    if (error < 1.0f)  return 4;
    if (error < 2.0f)  return 6;
    if (error < 3.0f)  return 8;
    if (error < 8.0f)  return 10;
    if (error < 12.0f) return 9;
    if (error < 18.0f) return 7;
    if (error < 25.0f) return 5;
    if (error < 35.0f) return 3;

    return 1;
}

int grade_combo(ComboState *combo, SimObservation obs)
{
    SimVec3 opponent_eye = sim_eye_pos(&obs.opp);
    float distance = sim_dist_to_player_aabb(
        opponent_eye,
        obs.self.pos
    );

    int opponent_can_reach = distance <= 3.0f; // 3 is range in vanilla survival

    if (combo->ticks_since_attack > 10)
        return 0;

    if (opponent_can_reach)
        return 0;

    if (combo->ticks_since_attack <= 2)
        return 15;

    if (combo->ticks_since_attack <= 5)
        return 10;

    return 0;
}

int grade_crit(Sim *sim)
{
    if (did_hit(sim, 0)) return 0;

    return sim->last_hit[0].crit ? 10 : 0;
}

int grade_hit_quality(Sim *sim)
{
    if (!did_hit(sim, 0))
        return 0;

    const SimHitBreakdown *hit = &sim->last_hit[0];

    int score = 0;

    float charge = hit->attack_scale;

    // Grade amount of charge 
    if (charge > 1.0f)
        charge = 1.0f;
    if (charge < 0.0f)
        charge = 0.0f;

    score += (int)roundf(charge * 10.0f);

    // Grade damage
    if (hit->took_full_damage) score += 5;
    else if (hit->was_hurt) score += 3;

    // Grade kb
    if (hit->knockback_attack) score += 5;
    else if (hit->default_kb_power > 0.0f) score += 3;
    return score;
}