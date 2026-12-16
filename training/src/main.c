#include "swordsim.h"
#include "combo.h"
#include "training.h"

int main(void)
{
    SimConfig cfg = sim_config_default();
    cfg.seed = 1; // TODO: randomize this
    cfg.log_enabled = false;

    // Training loop
    while (1)
    {
        int score = 0;

        Sim *sim = sim_create(&cfg);
        if(!sim) return 1;

        ComboState combo = {0};

        // 0 is ML model
        // 1 is Bot
        while (!sim->over) // While the match isnt over
        {
            SimObservation *o0 = NULL, *o1 = NULL; // The two simulated players

            sim_observe(sim, 0, o0);
            sim_observe(sim, 1, o1);

            SimInput in0 = sim_input_default();
            SimInput in1 = sim_input_default();

            // Get the model's input and input it into the simulator

            sim_step(sim, in0, in1);

            update_combo(&combo, sim, 0);
            set_score(&score, &combo, *o0, sim); // o0 is the RL/ML bot
        }
    }
}