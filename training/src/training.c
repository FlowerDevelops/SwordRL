#include <math.h>
#include "combo.h"

int grade_aim(ComboState *combo, SimObservation obs);
int grade_combo(ComboState *combo, SimObservation obs);
int grade_hit(SimObservation obs);

void set_score(int *score, ComboState *combo, SimObservation obs)
{
    *score = grade_aim(combo, obs) + grade_combo(combo, obs) + grade_hit(obs);
}

int grade_aim(ComboState *combo, SimObservation obs)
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

int grade_hit(SimObservation obs)
{
    
    return 0;
}