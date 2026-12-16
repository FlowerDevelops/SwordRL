#include <stdio.h>
#include "swordsim.h"

int main(void)
{
    Simconfig cfg = sim_config_default();
    cfg.seed = 65456456456;
    cfg.log_enabled = false;

    // Training loop
    while (true)
    {
        int score = 0;

        Sim *sim = sim_create(&cfg);
        if(!sim) return 1;

        // 0 is ML model
        // 1 is Bot
        while (!sim->over) // While the match isnt over
        {
            SimObservation o0, o1; // The two simulated players
            sim_observe(sim, 0, o0);
            sim_observe(sim, 1, o1);

            SimInput in0 = sim_input_default();
            SimInput in1 = sim_input_default();

            // Get the model's input and input it into the simulator

            sim_step(sim, in0, in1);

            set_score(&score, obs);
        }
    }
}