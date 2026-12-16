#include "combo.h"

void update_combo(ComboState *state, const Sim *sim, int player)
{
    int attacked = 0;
    int attacked_by_opponent = 0;

    for (int i = 0; i < sim->event_count; i++) {
        const SimEvent *e = &sim->events[i];

        if (e->type == SIM_EV_HIT) {
            if (e->player == player)
                attacked = 1;

            if (e->other == player)
                attacked_by_opponent = 1;
        }
    }

    // Ticks since RL bot last attacked
    if (attacked)
        state->ticks_since_attack = 0;
    else
        state->ticks_since_attack++;

    // Ticks since opponent last attacked RL bot
    if (attacked_by_opponent)
        state->ticks_since_attacked = 0;
    else
        state->ticks_since_attacked++;
}