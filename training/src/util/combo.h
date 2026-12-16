#ifndef COMBO_H
#define COMBO_H

typedef struct {
    int ticks_since_attack;
    int ticks_since_attacked;
} ComboState;

void update_combo(ComboState *state, const Sim *sim, int player);

#endif