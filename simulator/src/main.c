/* main.c - demo CLI: two bots fight one round to the death. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bots.h"
#include "swordsim.h"

static void usage(const char *argv0) {
    fprintf(stderr,
        "Usage: %s [options]\n"
        "  --seed N            master seed (default 1)\n"
        "  --ping-a MS         RTT for player A (default: randomized 10-30 ms per seed)\n"
        "  --no-random-ping    disable randomized episode ping (exact ping_ms/up/down as configured)\n"
        "  --ping-b MS         RTT for player B (default 0)\n"
        "  --jitter-a MS       +/- uplink jitter ms for A (default 0)\n"
        "  --jitter-b MS       +/- uplink jitter ms for B (default 0)\n"
        "  --sens-a F          mouse sensitivity 0..1 for A (default 0.5)\n"
        "  --sens-b F          mouse sensitivity 0..1 for B (default 0.5)\n"
        "  --skill-a F         bot skill 0..1 (default 0.55)\n"
        "  --skill-b F         bot skill 0..1 (default 0.55)\n"
        "  --dist F            start distance in blocks (default 26)\n"
        "  --max-seconds F     timeout (default 180)\n"
        "  --log PATH          match log path (default ./match-<id>.txt)\n"
        "  --replay FILE       re-simulate a match log's recorded inputs (same seed/config from its header)\n"
        "  --replay-log PATH   with --replay: also write the replayed match log to PATH (for diffing)\n"
        "  --no-log            disable logging\n"
        "  --quiet             only print the result line\n"
        "  --help\n", argv0);
}
static const char *arg_next(int argc, char **argv, int *i) {
    if (*i + 1 >= argc) { fprintf(stderr, "missing value for %s\n", argv[*i]); exit(2); }
    return argv[++(*i)];
}
/* Re-read a match log: header carries seed/sens/up/down/start distance;
 * every tick line carries the exact issued inputs (keys mask, mouse counts
 * at %.17g, attack flag). Feed them back through sim_step unchanged. */
static int run_replay(const char *path, const char *replay_log_path) {
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "cannot open replay file %s\n", path); return 2; }
    SimConfig cfg = sim_config_default();
    cfg.log_enabled = false;
    long cap_ticks = 1024, n_ticks = 0;
    SimInput *inputs = calloc((size_t)cap_ticks * 2, sizeof(SimInput));
    char line[4096];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#') {
            const char *p;
            if ((p = strstr(line, "seed="))) cfg.seed = strtoull(p + 5, NULL, 10);
            if ((p = strstr(line, "start_distance="))) cfg.start_distance = strtod(p + 15, NULL);
            /* bracketed lists: parse after '[' via strchr (no hard-coded offsets) */
            if ((p = strstr(line, "sens=["))) { const char *q = strchr(p, '['); if (q) sscanf(q + 1, "%f,%f", &cfg.sens[0], &cfg.sens[1]); }
            if ((p = strstr(line, "ping_ms=["))) { const char *q = strchr(p, '['); if (q) sscanf(q + 1, "%d,%d", &cfg.ping_ms[0], &cfg.ping_ms[1]); }
            if ((p = strstr(line, "up_ms=["))) { const char *q = strchr(p, '['); if (q) sscanf(q + 1, "%d,%d", &cfg.up_ms[0], &cfg.up_ms[1]); }
            if ((p = strstr(line, "down_ms=["))) { const char *q = strchr(p, '['); if (q) sscanf(q + 1, "%d,%d", &cfg.down_ms[0], &cfg.down_ms[1]); }
            if ((p = strstr(line, "jitter_ms=["))) { const char *q = strchr(p, '['); if (q) sscanf(q + 1, "%d,%d", &cfg.jitter_ms[0], &cfg.jitter_ms[1]); }
            if ((p = strstr(line, "ping_walk_bound="))) { const char *q = strchr(p, '='); if (q) cfg.ping_walk_bound_ms = strtod(q + 1, NULL); }
            if ((p = strstr(line, "ping_walk=["))) {
                const char *q = strchr(p, '[');
                int w0 = 0, w1 = 0;
                if (q && sscanf(q + 1, "%d,%d", &w0, &w1) == 2) { cfg.ping_walk[0] = w0 != 0; cfg.ping_walk[1] = w1 != 0; }
            }
            continue;
        }
        if (line[0] != 'T') continue;
        long tick; int player;
        if (sscanf(line, "T %ld P%d", &tick, &player) != 2) continue;
        if (tick >= cap_ticks) {
            long ncap = cap_ticks * 2;
            while (tick >= ncap) ncap *= 2;
            inputs = realloc(inputs, (size_t)ncap * 2 * sizeof(SimInput));
            memset(inputs + (size_t)cap_ticks * 2, 0, (size_t)(ncap - cap_ticks) * 2 * sizeof(SimInput));
            cap_ticks = ncap;
        }
        SimInput *in = &inputs[(size_t)tick * 2 + player];
        *in = sim_input_default();
        const char *p;
        if ((p = strstr(line, "IN keys="))) {
            int mask = atoi(p + 8);
            in->forward = mask & 1; in->back = mask & 2; in->left = mask & 4; in->right = mask & 8;
            in->jump = mask & 16; in->sprint = mask & 32; in->shift = mask & 64;
        }
        if ((p = strstr(line, "atk="))) in->attack = atoi(p + 4) != 0;
        if ((p = strstr(line, "mdx="))) in->mouse_dx = strtod(p + 4, NULL);
        if ((p = strstr(line, "mdy="))) in->mouse_dy = strtod(p + 4, NULL);
        if (tick + 1 > n_ticks) n_ticks = tick + 1;
    }
    fclose(f);
    if (replay_log_path) { cfg.log_enabled = true; snprintf(cfg.log_path, sizeof(cfg.log_path), "%s", replay_log_path); }
    Sim *sim = sim_create(&cfg);
    if (!sim) { free(inputs); return 1; }
    for (long t = 0; t < n_ticks && !sim->over; t++)
        sim_step(sim, inputs[(size_t)t * 2 + 0], inputs[(size_t)t * 2 + 1]);
    printf("replay: winner=%d death_tick=%ld ticks=%ld hp=[%.4f,%.4f] hits=[%ld,%ld]\n",
           sim->winner, sim->death_tick, sim->tick,
           (double)sim->fighter[0].health, (double)sim->fighter[1].health,
           sim->stats_hits[0], sim->stats_hits[1]);
    free(inputs);
    sim_destroy(sim);
    return 0;
}

int main(int argc, char **argv) {
    SimConfig cfg = sim_config_default();
    float skill_a = 0.55f, skill_b = 0.55f, max_seconds = 180.0f;
    bool quiet = false;
    const char *replay_path = NULL;
    const char *replay_log_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--help")) { usage(argv[0]); return 0; }
        else if (!strcmp(argv[i], "--seed")) cfg.seed = strtoull(arg_next(argc, argv, &i), NULL, 10);
        else if (!strcmp(argv[i], "--ping-a")) cfg.ping_ms[0] = atoi(arg_next(argc, argv, &i));
        else if (!strcmp(argv[i], "--ping-b")) cfg.ping_ms[1] = atoi(arg_next(argc, argv, &i));
        else if (!strcmp(argv[i], "--jitter-a")) cfg.jitter_ms[0] = atoi(arg_next(argc, argv, &i));
        else if (!strcmp(argv[i], "--jitter-b")) cfg.jitter_ms[1] = atoi(arg_next(argc, argv, &i));
        else if (!strcmp(argv[i], "--sens-a")) cfg.sens[0] = strtof(arg_next(argc, argv, &i), NULL);
        else if (!strcmp(argv[i], "--sens-b")) cfg.sens[1] = strtof(arg_next(argc, argv, &i), NULL);
        else if (!strcmp(argv[i], "--skill-a")) skill_a = strtof(arg_next(argc, argv, &i), NULL);
        else if (!strcmp(argv[i], "--skill-b")) skill_b = strtof(arg_next(argc, argv, &i), NULL);
        else if (!strcmp(argv[i], "--dist")) cfg.start_distance = strtod(arg_next(argc, argv, &i), NULL);
        else if (!strcmp(argv[i], "--max-seconds")) max_seconds = strtof(arg_next(argc, argv, &i), NULL);
        else if (!strcmp(argv[i], "--log")) { snprintf(cfg.log_path, sizeof(cfg.log_path), "%s", arg_next(argc, argv, &i)); }
        else if (!strcmp(argv[i], "--replay")) replay_path = arg_next(argc, argv, &i);
        else if (!strcmp(argv[i], "--replay-log")) replay_log_path = arg_next(argc, argv, &i);
        else if (!strcmp(argv[i], "--no-log")) cfg.log_enabled = false;
        else if (!strcmp(argv[i], "--no-random-ping")) cfg.ping_randomize = false;
        else if (!strcmp(argv[i], "--quiet")) quiet = true;
        else { fprintf(stderr, "unknown option %s\n", argv[i]); usage(argv[0]); return 2; }
    }
    if (replay_path) return run_replay(replay_path, replay_log_path);
    cfg.seed = cfg.seed ? cfg.seed : 1;
    Sim *sim = sim_create(&cfg);
    if (!sim) { fprintf(stderr, "failed to create sim\n"); return 1; }
    Bot ba, bb;
    BotParams pa = bot_params_for_skill(cfg.seed ^ 0xA5A5ULL, cfg.sens[0], skill_a);
    BotParams pb = bot_params_for_skill(cfg.seed ^ 0x5B5BULL, cfg.sens[1], skill_b);
    bot_init(&ba, &pa);
    bot_init(&bb, &pb);
    long max_ticks = (long)(max_seconds * 20.0f);
    int winner = sim_run_match(sim, bot_tick, &ba, bot_tick, &bb, max_ticks);
    if (!quiet) {
        printf("Minecraft %s sword PvP - %s\n", SIM_MC_VERSION, winner >= 0 ? "" : "(draw/timeout) ");
        if (winner >= 0) printf("Winner: P%d at tick %ld (%.1fs)\n", winner, sim->death_tick, sim->death_tick / 20.0);
        else printf("No winner after %ld ticks\n", sim->tick);
        for (int p = 0; p < 2; p++) {
            printf("P%d hp=%.2f hits=%ld crits=%ld whiffs=%ld server_rejected=%ld dmg=%.2f\n", p,
                   (double)sim->fighter[p].health, sim->stats_hits[p], sim->stats_crits[p],
                   sim->stats_whiffs[p], sim->stats_server_rejected[p], sim->stats_damage_dealt[p]);
        }
        {
            char ja[40], jb[40];
            if (sim->lag_walk_active[0]) snprintf(ja, sizeof(ja), "walk±%.1fms", sim->cfg.ping_walk_bound_ms);
            else snprintf(ja, sizeof(ja), "jitter±%dms", sim->cfg.jitter_ms[0]);
            if (sim->lag_walk_active[1]) snprintf(jb, sizeof(jb), "walk±%.1fms", sim->cfg.ping_walk_bound_ms);
            else snprintf(jb, sizeof(jb), "jitter±%dms", sim->cfg.jitter_ms[1]);
            printf("Ping: A up=%dms down=%dms %s | B up=%dms down=%dms %s (RTT %d/%d ms)\n",
                   sim->cfg.up_ms[0], sim->cfg.down_ms[0], ja,
                   sim->cfg.up_ms[1], sim->cfg.down_ms[1], jb,
                   sim->cfg.ping_ms[0], sim->cfg.ping_ms[1]);
        }
        if (cfg.log_enabled) printf("Log: %s\n", sim->log_filename);
    } else {
        if (winner >= 0) printf("P%d tick=%ld\n", winner, sim->death_tick);
        else printf("draw tick=%ld\n", sim->tick);
    }
    sim_destroy(sim);
    return winner >= 0 ? 0 : 3;
}
