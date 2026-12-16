#ifndef COMBO_H
#define COMBO_H

#include "swordsim.h"

typedef struct {
    int ticks_since_attack;
    int ticks_since_attacked;
    // Keep your other existing fields here.
} ComboState;

void update_combo(ComboState *state, const Sim *sim, int player);

#endif