#include <math.h>

void set_score(int *score, SimObservation obs)
{
    int aim_grade = grade_aim_error(obs);

    *score = aim_grade;
}

int grade_aim_error(SimObservation obs)
{
    float yaw = fabsf(obs.aim.yaw_err_center);
    float pitch = fabsf(obs.aim.pitch_err_center);

    if (!obs.aim.crosshair_on_target)
        return 0;

    float error = fmaxf(yaw, pitch);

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