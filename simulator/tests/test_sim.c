/* test_sim.c - asserts against hand-computed 26.4 vanilla values. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "swordsim.h"

static int approx(double a, double b, double eps) { return fabs(a - b) <= eps; }

static Sim *make(double dist, int ping_ms) {
    SimConfig c = sim_config_default();
    c.log_enabled = false;
    c.log_path[0] = '\0';
    c.up_ms[0] = c.up_ms[1] = c.down_ms[0] = c.down_ms[1] = ping_ms / 2;
    c.ping_ms[0] = c.ping_ms[1] = ping_ms;
    Sim *s = sim_create(&c);
    assert(s);
    /* put fighters close, facing each other along +X/-X */
    sim_teleport(s, 0, (SimVec3){ -dist / 2, 0, 0 }, -90.0f, 0.0f);
    sim_teleport(s, 1, (SimVec3){ dist / 2, 0, 0 }, 90.0f, 0.0f);
    return s;
}
static SimInput idle(void) { return sim_input_default(); }

int main(void) {
    /* 1. Mouse conversion: sens 0.5 -> ((0.3+0.2)^3)*8 = 1.0 per count; yaw/count = 0.15 deg */
    assert(approx(sim_sensitivity_factor(0.5f), 1.0, 1e-6));
    assert(approx(sim_yaw_per_count(0.5f), 0.15, 1e-6));
    {
        double dx, dy;
        sim_look_delta_to_counts(0.5f, 15.0f, -30.0f, &dx, &dy);
        assert(approx(dx, 100.0, 1e-4) && approx(dy, -200.0, 1e-4));
    }
    /* sens 0 -> (0.2^3)*8*0.15 = 0.0096 deg/count */
    assert(approx(sim_yaw_per_count(0.0f), 0.0096, 1e-7));
    /* sens 1 -> (0.8^3)*8*0.15 = 0.6144 */
    assert(approx(sim_yaw_per_count(1.0f), 0.6144, 1e-6));

    /* 2. Full-charge non-crit standing hit: total 10.0, armor -> 3.0, protection16 -> 1.08 HP.
       (Attack issued in the client phase of tick t resolves at tick t+1 server delivery.) */
    {
        Sim *s = make(3.0, 0);
        SimInput a = idle(); a.attack = true;
        sim_step(s, a, idle());
        sim_step(s, idle(), idle());
        const SimHitBreakdown *h = &s->last_hit[0];
        assert(h->valid && h->was_hurt && !h->crit && !h->knockback_attack);
        assert(approx(h->attack_scale, 1.0, 1e-6));
        assert(approx(h->total_damage, 10.0, 1e-4));
        assert(approx(h->after_armor, 3.0, 1e-4));
        assert(approx(h->after_magic, 1.08, 1e-4));
        assert(approx(s->fighter[1].health, 20.0 - 1.08, 1e-4));
        /* default KB only (not sprinting): vel.x = 0/2 - 0.4 (dir +X), then ground friction .546 applied in same tick travel */
        sim_destroy(s);
    }
    /* 3. Sprint full-charge hit: knockback_attack, extra KB 0.5 along attacker yaw.
       Attacker yaw -90 => look dir (+1,0,0). Victim vel before default = 0.
       after default: vx=-0.4 ; after extra: vx = -0.4/2 - 0.5 = -0.7 (before travel friction) */
    {
        Sim *s = make(3.0, 0);
        s->fighter[0].sprinting = true;
        s->srv_sprint_broken[0] = false;
        /* keep sprint alive during the tick: server sprint logic needs forward+sprint keys */
        SimInput a = idle(); a.attack = true; a.forward = true; a.sprint = true;
        sim_step(s, a, idle());
        sim_step(s, idle(), idle()); /* resolution tick */
        const SimHitBreakdown *h = &s->last_hit[0];
        assert(h->valid && h->knockback_attack && approx(h->extra_kb_power, 0.5, 1e-6));
        assert(approx(h->vel_after_default.x, 0.4, 1e-5)); /* pushed +X, away from attacker at -X */
        assert(approx(h->vel_after_extra.x, 0.7, 1e-5));   /* 0.4/2 + 0.5 along attacker look (+X) */
        assert(approx(h->vel_after_extra.y, 0.4, 1e-5)); /* min(0.4, vy/2+0.5) on ground */
        sim_destroy(s);
    }
    /* 4. Crit: airborne, falling, not sprinting, full charge => total 13.5, final 1.6281 */
    {
        Sim *s = make(2.0, 0); /* close enough that the pitched-down raycast passes the <3.0 filter */
        s->fighter[0].pos.y = 1.2; s->fighter[0].on_ground = false; s->fighter[0].fall_distance = 1.0;
        s->fighter[0].vel.y = -0.5;
        s->fighter[0].pitch = 35.0f; s->client_pitch[0] = 35.0f; /* aim down at the opponent from the air */
        SimInput a = idle(); a.attack = true;
        sim_step(s, a, idle());
        sim_step(s, idle(), idle()); /* resolution tick: still falling, fallDistance>0 */
        const SimHitBreakdown *h = &s->last_hit[0];
        assert(h->crit && approx(h->total_damage, 13.5, 1e-4));
        assert(approx(h->after_magic, 1.6281, 1e-4)); /* 13.5*(1-16.625/25)=4.5225; *0.36 */
        sim_destroy(s);
    }
    /* 5. Weak hit: immediately after a swing ticker=1 (end of tick increment) -> next tick
       scale=(1+0.5)/12.5=0.12, total = 7*(0.2+0.8*0.0144)+3*0.12 = 1.84048... and note victim
       damage-opening rules: second hit 1 tick later is inside cooldown>10 window with smaller
       damage <= lastHurt => no damage at all. */
    {
        Sim *s = make(2.0, 0); /* close enough that the 2nd swing still passes the client raycast (<3.0) */
        /* victim gives: first full hit sets cooldown 20 & lastHurt 10 */
        SimInput a = idle(); a.attack = true;
        sim_step(s, a, idle());
        sim_step(s, idle(), idle()); /* first hit resolves */
        float hp1 = s->fighter[1].health;
        SimInput a2 = idle(); a2.attack = true;
        sim_step(s, a2, idle());
        sim_step(s, idle(), idle()); /* second hit resolves (blocked) */
        const SimHitBreakdown *h = &s->last_hit[0];
        assert(h->valid && !h->was_hurt); /* blocked by damage cooldown window */
        assert(approx(s->fighter[1].health, hp1, 1e-6));
        sim_destroy(s);
    }
    /* 6. Mouse turn through sim_step: 100 counts at sens .5 => +15 deg yaw, server-applied at ping 0 */
    {
        Sim *s = make(10.0, 0);
        SimInput a = idle(); a.mouse_dx = 100.0; a.mouse_dy = -50.0;
        sim_step(s, a, idle());
        assert(approx(s->client_yaw[0], -90.0 + 15.0, 1e-4));
        assert(approx(s->client_pitch[0], -7.5, 1e-4));
        sim_destroy(s);
    }
    /* 7. Lag: ping 100ms => up 50ms = 1 tick. Attack issued tick t lands tick t+1, not tick t. */
    {
        Sim *s = make(3.0, 100);
        SimInput a = idle(); a.attack = true;
        sim_step(s, a, idle());
        assert(approx(s->fighter[1].health, 20.0, 1e-6));
        sim_step(s, idle(), idle());
        assert(s->fighter[1].health < 20.0f);
        sim_destroy(s);
    }
    /* 8. Sprint steady-state speed on ground ~0.27-0.29 blocks/tick; jump apex ~1.1-1.4 blocks */
    {
        Sim *s = make(200.0, 0);
        sim_teleport(s, 0, (SimVec3){ 0, 0, 0 }, -90.0f, 0.0f);
        double x0 = 0;
        for (int t = 0; t < 80; t++) {
            SimInput a = idle(); a.forward = true; a.sprint = true;
            sim_step(s, a, idle());
            if (t == 40) x0 = s->fighter[0].pos.x;
        }
        double per_tick = (s->fighter[0].pos.x - x0) / 40.0;
        assert(per_tick > 0.25 && per_tick < 0.30);
        sim_destroy(s);
        Sim *s2 = make(200.0, 0);
        double apex = 0;
        for (int t = 0; t < 30; t++) {
            SimInput a = idle(); a.jump = true;
            sim_step(s2, a, idle());
            if (s2->fighter[0].pos.y > apex) apex = s2->fighter[0].pos.y;
        }
        assert(apex > 1.05 && apex < 1.45);
        sim_destroy(s2);
    }
    /* 9. Death ends the match and names the winner */
    {
        Sim *s = make(3.0, 0);
        sim_debug_set_health(s, 1, 1.0f);
        SimInput a = idle(); a.attack = true;
        sim_step(s, a, idle());
        sim_step(s, idle(), idle()); /* resolution tick */
        assert(s->over && s->winner == 0);
        sim_destroy(s);
    }
    /* 10. Relative aim: facing opponent => ~0 error; facing away => ~180 yaw error */
    {
        SimVec3 eye = { 0, 1.62, 0 };
        SimAim aim;
        sim_compute_aim(eye, -90.0f, 0.0f, (SimVec3){ 3, 0, 0 }, &aim);
        assert(fabs(aim.yaw_err_center) < 1.0 && aim.crosshair_on_target);
        assert(approx(aim.dist_eye_to_aabb, 2.7, 1e-6));
        sim_compute_aim(eye, 90.0f, 0.0f, (SimVec3){ 3, 0, 0 }, &aim);
        assert(fabs(aim.yaw_err_center) > 170.0f && !aim.crosshair_on_target);
    }
    /* 11. Partial-cooldown sprint hit: damage = (10 - lastHurt) through armor+protection,
       NO default KB and NO extra sprint-KB movement (markHurt/syncVelocity gating:
       no ClientboundSetEntityMotionPacket is sent on a non-full hit). */
    {
        Sim *s = make(2.0, 0);
        s->fighter[0].attack_ticker = 0; s->client_ticker[0] = 0;
        SimInput a = idle(); a.attack = true;
        sim_step(s, a, idle());
        sim_step(s, idle(), idle()); /* weak hit resolves */
        const SimHitBreakdown *h1 = &s->last_hit[0];
        /* server ticker is 1 at resolution (incremented on the issue tick): scale=(1+0.5)/12.5=0.12,
           total = 7*(0.2+0.8*0.12^2) + 3*0.12 = 1.48064+0.36 = 1.84064 */
        assert(h1->valid && h1->was_hurt && approx(h1->total_damage, 1.84064, 1e-4));
        float hp1 = s->fighter[1].health;
        /* second hit: forced full charge + sprinting, inside the >10 cooldown window */
        s->fighter[0].attack_ticker = 9999; s->client_ticker[0] = 9999; s->fighter[0].sprinting = true;
        SimInput a2 = idle(); a2.attack = true; a2.forward = true; a2.sprint = true;
        sim_step(s, a2, idle());
        sim_step(s, idle(), idle()); /* partial hit resolves */
        const SimHitBreakdown *h = &s->last_hit[0];
        assert(h->valid && h->was_hurt && !h->took_full_damage && h->knockback_attack);
        assert(approx(h->vel_after_extra.x, h->vel_after_default.x, 1e-9));
        assert(approx(h->vel_after_extra.z, h->vel_after_default.z, 1e-9));
        /* partial = 10 - 1.84064 = 8.15936 -> armor -> protection x0.36 */
        double partial = 10.0 - 1.84064;
        double expected = partial * (1.0 - (20.0 - partial / 4.0) / 25.0) * 0.36;
        assert(approx(hp1 - s->fighter[1].health, expected, 1e-3));
        sim_destroy(s);
    }
    /* 12. Fall damage bypasses armor (bypasses_armor tag: "fall"): only Protection EPF
       reduces it, and armor takes NO durability damage. */
    {
        Sim *s = make(10.0, 0);
        s->fighter[1].pos.y = 6.0; s->fighter[1].on_ground = false; s->fighter[1].vel.y = -0.2;
        int armor_before[4]; memcpy(armor_before, s->fighter[1].armor_durability, sizeof(armor_before));
        for (int t = 0; t < 120 && s->fighter[1].health >= 20.0f; t++)
            sim_step(s, idle(), idle());
        assert(s->fighter[1].health < 20.0f && s->fighter[1].on_ground);
        for (int i = 0; i < 4; i++) assert(s->fighter[1].armor_durability[i] == armor_before[i]);
        double drop = 20.0 - s->fighter[1].health;
        double raw = drop / 0.36; /* protection-only reduction: drop = floorFall * 0.36 */
        assert(approx(raw, round(raw), 0.01));
        assert(s->stats_fall_damage_taken[1] >= 1.0); /* health actually lost (post-protection) */
        assert(raw >= 2.99); /* fell ~6 blocks -> raw fall damage 3 before protection (float eps) */
        sim_destroy(s);
    }
    /* 13. Determinism contract: same inputs + same ping config => identical
       trajectory, even with different cfg.seed and jitter enabled.
       Inputs from a fixed test-local LCG (independent of any sim seed). */
    {
        Sim *sims[2];
        for (int k = 0; k < 2; k++) {
            SimConfig c = sim_config_default();
            c.log_enabled = false;
            c.seed = k == 0 ? 111 : 999999; /* must NOT affect trajectory */
            c.ping_ms[0] = 120; c.ping_ms[1] = 70;
            c.jitter_ms[0] = 35; c.jitter_ms[1] = 20;
            sims[k] = sim_create(&c);
            assert(sims[k]);
        }
        uint64_t lcg = 0x123456789ULL;
        for (int t = 0; t < 700; t++) {
            SimInput ins[2];
            for (int p = 0; p < 2; p++) {
                lcg = lcg * 6364136223846793005ULL + 1442695040888963407ULL;
                uint64_t r = lcg >> 33;
                ins[p] = sim_input_default();
                ins[p].forward = (r & 1) || t < 40;
                ins[p].left = (r >> 1) & 1; ins[p].right = (r >> 2) & 1;
                ins[p].jump = ((r >> 3) & 0xF) == 0;
                ins[p].sprint = (r >> 4) & 1;
                ins[p].attack = (t % 11) == 0;
                ins[p].mouse_dx = (double)((int)(r >> 8) % 81) - 40;
                ins[p].mouse_dy = (double)((int)(r >> 16) % 41) - 20;
            }
            sim_step(sims[0], ins[0], ins[1]);
            sim_step(sims[1], ins[0], ins[1]);
            for (int p = 0; p < 2; p++) {
                const SimFighterState *a = &sims[0]->fighter[p], *b = &sims[1]->fighter[p];
                assert(a->pos.x == b->pos.x && a->pos.y == b->pos.y && a->pos.z == b->pos.z);
                assert(a->vel.x == b->vel.x && a->vel.y == b->vel.y && a->vel.z == b->vel.z);
                assert(a->health == b->health && a->yaw == b->yaw && a->pitch == b->pitch);
                assert(a->sword_durability == b->sword_durability);
            }
            if (sims[0]->over) break;
        }
        assert(sims[0]->tick == sims[1]->tick && sims[0]->winner == sims[1]->winner);
        sim_destroy(sims[0]); sim_destroy(sims[1]);
    }
    /* 14. Sprint gating: the sprint input only applies while W (forward) is held.
       Sprint key alone / strafe alone never sprints; releasing W drops sprint the same tick. */
    {
        /* A: sprint key only, no W -> never sprinting, no forward displacement */
        Sim *sa = make(200.0, 0);
        sim_teleport(sa, 0, (SimVec3){ 0, 0, 0 }, -90.0f, 0.0f);
        for (int t = 0; t < 40; t++) {
            SimInput a = idle(); a.sprint = true;
            sim_step(sa, a, idle());
            assert(!sa->fighter[0].sprinting);
        }
        assert(approx(sa->fighter[0].pos.x, 0.0, 1e-9));
        sim_destroy(sa);
        /* B: strafe + sprint key, no W -> never sprinting */
        Sim *sb = make(200.0, 0);
        sim_teleport(sb, 0, (SimVec3){ 0, 0, 0 }, -90.0f, 0.0f);
        for (int t = 0; t < 40; t++) {
            SimInput a = idle(); a.sprint = true; a.left = true;
            sim_step(sb, a, idle());
            assert(!sb->fighter[0].sprinting);
        }
        sim_destroy(sb);
        /* C: W + sprint key -> sprinting and faster than W alone; release W -> sprint off same tick */
        Sim *sc = make(200.0, 0);
        sim_teleport(sc, 0, (SimVec3){ 0, 0, 0 }, -90.0f, 0.0f);
        SimInput w = idle(); w.forward = true; w.sprint = true;
        sim_step(sc, w, idle());
        assert(sc->fighter[0].sprinting);
        for (int t = 0; t < 39; t++) sim_step(sc, w, idle());
        double x_sprint = sc->fighter[0].pos.x;
        SimInput rel = idle(); rel.sprint = true; /* W released, sprint key still held */
        sim_step(sc, rel, idle());
        assert(!sc->fighter[0].sprinting);
        sim_destroy(sc);
        Sim *sd = make(200.0, 0);
        sim_teleport(sd, 0, (SimVec3){ 0, 0, 0 }, -90.0f, 0.0f);
        SimInput wo = idle(); wo.forward = true;
        for (int t = 0; t < 40; t++) sim_step(sd, wo, idle());
        double x_walk = sd->fighter[0].pos.x;
        assert(x_sprint > x_walk * 1.15); /* sprint multiplier 1.3 on ground speed */
        sim_destroy(sd);
    }
    /* 15. Randomized episode ping: drawn from seed in [10,30] ms, reproducible
       per seed, varies across seeds, explicit ping wins, and trajectories stay
       exactly reproducible under the fractional-delay realization. */
    {
        int seen[64] = { 0 };
        for (uint64_t seed = 1; seed <= 24; seed++) {
            SimConfig c = sim_config_default();
            c.seed = seed; c.log_enabled = false;
            sim_config_apply_ping(&c);
            for (int p = 0; p < 2; p++) {
                assert(c.ping_ms[p] >= 10 && c.ping_ms[p] <= 30);
                assert(c.up_ms[p] == c.ping_ms[p] / 2 && c.down_ms[p] == c.ping_ms[p] / 2);
                assert(c.jitter_ms[p] == 0); /* randomized players use bounded walk, not per-packet jitter */
                seen[c.ping_ms[p]] = 1;
            }
        }
        int distinct = 0; for (int i = 0; i < 64; i++) distinct += seen[i];
        assert(distinct >= 8); /* episode seeds actually vary the latency */
        /* same seed -> same ping (exact config) */
        SimConfig c1 = sim_config_default(), c2 = sim_config_default();
        c1.seed = c2.seed = 777;
        sim_config_apply_ping(&c1); sim_config_apply_ping(&c2);
        assert(c1.ping_ms[0] == c2.ping_ms[0] && c1.ping_ms[1] == c2.ping_ms[1]);
        /* explicit ping is never overridden */
        SimConfig c3 = sim_config_default();
        c3.ping_ms[0] = 120; c3.up_ms[0] = c3.down_ms[0] = -1;
        sim_config_apply_ping(&c3);
        assert(c3.ping_ms[0] == 120 && c3.up_ms[0] == 60 && c3.jitter_ms[0] == 0);
        /* randomize off -> exact configured ping */
        SimConfig c4 = sim_config_default();
        c4.ping_randomize = false;
        sim_config_apply_ping(&c4);
        assert(c4.ping_ms[0] == 0 && c4.up_ms[0] == 0);
        /* trajectory determinism with randomized ping active (fractional delays) */
        Sim *sims[2];
        for (int k = 0; k < 2; k++) {
            SimConfig c = sim_config_default();
            c.log_enabled = false; c.seed = 4242;
            sims[k] = sim_create(&c); assert(sims[k]);
        }
        assert(sims[0]->cfg.ping_ms[0] == sims[1]->cfg.ping_ms[0]);
        assert(sims[0]->lag_walk_active[0] && sims[0]->lag_walk_active[1]);
        double walk_min[2] = { 1e9, 1e9 }, walk_max[2] = { -1e9, -1e9 };
        for (int t = 0; t < 400 && !sims[0]->over; t++) {
            SimInput a = idle(), b = idle();
            a.forward = true; a.sprint = true; a.attack = (t % 13) == 0;
            a.mouse_dx = (t % 7) - 3;
            b.forward = true; b.sprint = true; b.attack = (t % 17) == 0;
            b.mouse_dx = 3 - (t % 7);
            sim_step(sims[0], a, b);
            sim_step(sims[1], a, b);
            for (int p = 0; p < 2; p++) {
                assert(sims[0]->fighter[p].pos.x == sims[1]->fighter[p].pos.x);
                assert(sims[0]->fighter[p].health == sims[1]->fighter[p].health);
                /* within-match latency drift bound: total range <= 5 ms (one-way offset ±2.5) */
                double off = sims[0]->lag_walk_ms[p];
                assert(off >= -2.5 && off <= 2.5);
                if (off < walk_min[p]) walk_min[p] = off;
                if (off > walk_max[p]) walk_max[p] = off;
                assert(sims[0]->lag_walk_ms[p] == sims[1]->lag_walk_ms[p]);
            }
        }
        for (int p = 0; p < 2; p++) assert(walk_max[p] - walk_min[p] <= 5.0);
        sim_destroy(sims[0]); sim_destroy(sims[1]);
    }
    printf("all swordsim tests passed\n");
    return 0;
}
