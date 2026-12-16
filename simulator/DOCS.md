# SwordSim Interface Guide

1v1 diamond-sword PvP simulator (Minecraft **26.4** rules) in C11.
Two fighters, 26 blocks apart, 20 HP / food 20 / saturation 5, full diamond
armor (Protection IV, Unbreaking III), diamond sword (Sharpness V,
Unbreaking III), no shield/offhand/items. One round, to the death, 20 TPS.

This document is the *interface* reference: how to build against the library,
configure a match, feed inputs, read observations/events, and get identical
results on rerun. For vanilla formulas and their jar sources, see `README.md`.

**New here?** Start with §2 (mental model), §3 (complete minimal loop), then
the **§16 Recipes cookbook** (sprint forward, sprint-jump, jump only, move
back, attack, crit, "did I get hit?", …). Reference sections: §5 config,
§6 inputs, §8 observations, §9 events, §10 helpers, §11 determinism/replay,
§12 CLI, §15 troubleshooting.

---

## 1. Build & link

```sh
make            # builds ./swordsim (demo CLI, needs any C11 compiler)
make test       # builds and runs tests/test_sim.c (asserts stay live: -UNDEBUG)
```

To link the engine into your own program, compile these two files with your
code and add `-Iinclude -lm`:

```
src/swordsim.c     # the engine (everything)
src/bots.c         # optional demo bots (only if you use bots.h)
#include "swordsim.h"   // engine API
#include "bots.h"       // optional demo bots
```

No other dependencies. The engine is plain C11 structs + functions: no
globals are mutated per-sim (one exception: the `Mth` sine table is built
once, lazily — see Thread safety).

## 2. Mental model (read this first)

There is **one authoritative world** (`Sim`), ticked at 20 TPS (1 tick = 50 ms).
Players are indexed `0` and `1` everywhere (`P0`, `P1`).

Per tick you do exactly this:

```
observe(P0) + observe(P1)  ->  produce SimInput for each  ->  sim_step(in0, in1)
```

World phases inside `sim_step` (mirrors the client/server split):

| Phase | What happens |
|---|---|
| A. Enqueue | This tick's input packets (keys + rotation) queued per player |
| B. Server delivery | Due packets applied FIFO: turns/keys, then attack packets resolved (`Player.attack`, range re-validation) |
| C. Movement | Entity ticks: sprint logic, input shaping, jump, physics, food tick |
| D. Client attack | Mouse counts applied to *client* yaw/pitch; attack raycast from the post-move eye vs the perceived opponent; attack packet queued |
| E. Bookkeeping | Client tickers/missTime advance, snapshots stored, log lines written |

Consequences that surprise people:

* An attack requested on tick *t* resolves at a later tick's phase B
  (next tick at 0 ping; later with latency). Damage/KB you see in
  `fighter[].health` after `sim_step` reflects everything delivered by then.
* `sim_observe(p)` builds the view for the *next* step: `self`/`opp` are
  snapshots delayed by **this player's downlink**, while
  `client_yaw/client_pitch/client_attack_*` are instant (a real client turns
  and charges attacks locally, only the server copy lags).

### Coordinates & angles (vanilla conventions)

| Quantity | Convention |
|---|---|
| `pos` | Feet-center position. `y=0` is the ground plane (flat, infinite). Player AABB: width 0.6, height 1.8, eye at `pos.y + 1.62` |
| `vel` | Delta movement in **blocks/tick** |
| `yaw` | Degrees. `0` = facing +Z (south), `-90` = +X (east), `90` = −X, `180` = −Z. Increases turning right when viewed from above with +X east/+Z south screen conventions — use the helpers, don't hand-derive |
| `pitch` | Degrees. `−90` = straight up, `0` = horizontal, `+90` = straight down |
| Mouse | `mouse_dx > 0` = mouse right ⇒ yaw increases. `mouse_dy > 0` = mouse down ⇒ pitch increases |
| Spawn | P0 at `(−dist/2, 0, 0)` yaw `−90` (faces P1); P1 at `(+dist/2, 0, 0)` yaw `90` |

## 3. Quick start — direct loop (RL-style)

```c
#include <stdio.h>
#include "swordsim.h"

int main(void) {
    SimConfig cfg = sim_config_default();
    cfg.seed = 42;            /* episode seed: draws this match's ping (see §7) */
    cfg.log_enabled = false;  /* RL loops: disable the per-tick log file */
    Sim *sim = sim_create(&cfg);
    if (!sim) return 1;
    printf("drawn ping RTT: %d/%d ms\n", sim->cfg.ping_ms[0], sim->cfg.ping_ms[1]);

    while (!sim->over && sim_tick(sim) < 20 * 120) {
        SimObservation o0, o1;
        sim_observe(sim, 0, &o0);
        sim_observe(sim, 1, &o1);

        SimInput in0 = sim_input_default(), in1 = sim_input_default();
        /* both run at each other, aim with mouse counts, swing when charged */
        in0.forward = in0.sprint = true;
        in0.attack = o0.client_attack_scale > 0.9f && o0.aim.crosshair_on_target;
        double dx, dy;
        sim_look_delta_to_counts(sim->cfg.sens[0], o0.aim.yaw_err_center,
                                 o0.aim.pitch_err_center, &dx, &dy);
        in0.mouse_dx = dx; in0.mouse_dy = dy;

        in1.forward = in1.sprint = true;
        in1.attack = o1.client_attack_scale > 0.9f && o1.aim.crosshair_on_target;
        sim_look_delta_to_counts(sim->cfg.sens[1], o1.aim.yaw_err_center,
                                 o1.aim.pitch_err_center, &dx, &dy);
        in1.mouse_dx = dx; in1.mouse_dy = dy;

        sim_step(sim, in0, in1);
    }
    printf("winner=%d ticks=%ld\n", sim->winner, sim_tick(sim));
    sim_destroy(sim);
    return 0;
}
```

## 4. Quick start — bot callbacks

If you prefer push-style control, register a `SimBotFn` per player:

```c
typedef void (*SimBotFn)(const SimObservation *obs, SimInput *in, void *ctx);
int sim_run_match(Sim *sim, SimBotFn bot0, void *ctx0,
                  SimBotFn bot1, void *ctx1, long max_ticks);
```

`sim_run_match` observes both players, calls your functions, and steps until
`max_ticks` or someone dies. Returns winner (`0`/`1`, or `-1` draw/timeout).

Ready-made demo bots are in `bots.h` (aim by mouse counts, sprint/KB attacks,
crit jumps, strafe):

```c
#include "bots.h"

Bot a, b;
BotParams pa = bot_params_for_skill(1234, cfg.sens[0], 0.6f); /* skill 0..1 */
BotParams pb = bot_params_for_skill(5678, cfg.sens[1], 0.6f);
bot_init(&a, &pa); bot_init(&b, &pb);
int winner = sim_run_match(sim, bot_tick, &a, bot_tick, &b, 20L * 180);
```

`BotParams` fields: `sens` (must match `SimConfig.sens[player]`),
`aim_noise_deg`, `aim_center_height` (0.9 = hitbox middle), `lead_factor`
(0..1 velocity lead for the uplink delay), `reaction_ticks`, `preferred_eye_dist`,
`attack_scale_min`, `crit_jump_prob`, `strafe_switch_prob`, `quantize_counts`
(round mouse counts to integers like a physical mouse), `seed`.
`bot_params_for_skill(seed, sens, skill)` maps skill 0..1 to all of the above
(aim noise 3.2°→0.35°, reaction 6→0 ticks, crit probability 0.05→0.55, …).

## 5. Configuration (`SimConfig`)

Start from `sim_config_default()`, override fields, pass to `sim_create`.
`sim_create` **copies** the config and resolves ping (`sim_config_apply_ping`
semantics) — later edits to your copy have no effect. Read the *effective*
config back from `sim->cfg` (this is where drawn ping values appear).

| Field | Default | Meaning |
|---|---|---|
| `seed` | `1` | Episode seed. Only two effects: (a) draws the randomized ping (§7), (b) recorded in the log header, (c) CLI demo-bot seeding in `main.c`. It does **not** seed engine RNG directly — same effective ping config ⇒ same trajectory |
| `start_distance` | `26.0` | Blocks between spawns |
| `sens[2]` | `0.5, 0.5` | Vanilla sensitivity 0..1 per player (mouse conversion, helpers) |
| `ping_ms[2]` | `0, 0` (= unspecified) | RTT per player; split evenly up/down unless overridden |
| `up_ms[2]`, `down_ms[2]` | `-1` | One-way delays; `-1` = derive as `ping_ms/2`. Any value ≥ 0 is explicit and wins over ping randomization |
| `jitter_ms[2]` | `0` | Explicit mode only: ±uniform ms per uplink packet (independent draws). Ignored for players in bounded-walk mode |
| `ping_randomize` | `true` | Draw unspecified pings from `[ping_rand_min_ms, ping_rand_max_ms]` |
| `ping_rand_min_ms`, `ping_rand_max_ms` | `10`, `30` | Draw range for randomized RTT |
| `ping_walk[2]` | `false, false` | Force bounded-drift walk for that player even with explicit ping (replay sets this from the header) |
| `ping_walk_bound_ms` | `2.5` | Max one-way latency deviation from base in walk mode → total in-match range ≤ 2×bound (default ≤5 ms) |
| `max_ticks` | `0` | Hard stop in `sim_step` (0 = unlimited; `sim_run_match` takes its own limit) |
| `full_observation` | `false` | `true` = controllers see true current state (god mode/debug) instead of downlink-delayed snapshots |
| `log_enabled` | `true` | Per-tick match log (disable for RL throughput) |
| `log_path[256]` | `""` | Explicit log path; `""` = auto `./match-<id>.txt` in the cwd (never clobbers; suffix `-1`, `-2`, … on collision) |
| `match_id[64]` | `""` | Explicit id used in the auto filename/header; `""` = deterministic config-hash id |

**Ping precedence per player:** explicit `up_ms/down_ms` (≥0) > explicit
`ping_ms` (≠0) > randomized draw (if `ping_randomize`) > 0.
Randomized draw also auto-enables bounded walk (`ping_walk`) for that player.
`sim_config_apply_ping(cfg)` is public if you want to resolve a config
yourself before creation (idempotent for already-resolved configs).

## 6. Inputs (`SimInput`) — reference

One per player per tick. Plain data (no pointers) — safe to build from
Python bindings, RL policies, replays, etc. Start from `sim_input_default()`.

| Field | Semantics |
|---|---|
| `forward/back/left/right` | Digital keys (W/S/A/D). Opposites cancel in the move vector (`forward&&back` = no forward impulse). Left is +X-side strafe in vanilla input space — the engine handles the rotation; just set the key you mean |
| `jump` | Held state. Jump fires on ground when `noJumpDelay==0` (10-tick landing lockout after a jump) |
| `sprint` | Sprint **key**. Only takes effect while forward impulse is held (W, not back-cancelled): sprint-key alone never sprints, releasing W drops sprint the same tick. Double-tapping W (within 7 ticks) also sprints without this key |
| `shift` | Sneak: ×0.3 movement-speed factor, cancels sprint-start, resets double-tap timer |
| `attack` | Swing *request* this tick. Not a guaranteed hit: subject to miss-time (10 ticks after a whiff), the client raycast (post-move eye vs perceived opponent, hit point must be < 3.0 blocks, ground-first = block swing), then server range validation (eye→AABB ≤ 6.0) and damage-cooldown rules. Holding it every tick is legal (weak/low-scale spam); a whiff resets your client charge and triggers miss-time |
| `mouse_dx`, `mouse_dy` | **Raw accumulated mouse counts this tick** (may be fractional from a policy; physical mice give integers). Converted exactly like vanilla: `yaw += dx · per_count`, `pitch += dy · per_count` (clamped ±90°), where `per_count = ((sens·0.6+0.2)³·8) · 0.15` degrees. Use `sim_look_delta_to_counts()` to convert a desired angle change into counts |

Notes:

* Sprinting is a *state* the engine derives from keys+food (>6 required to
  start/stay — food never gets near 6 in this kit). Landing a sprint-KB hit
  clears it until the sprint key/forward is released/re-pressed.
* After an attack *lands* (client hit), charge resets; full strength
  (`attack_scale > 0.9`) needs 12 ticks from reset (delay 12.5). Partial
  swings deal scaled damage: `7·(0.2+0.8·scale²) + 3·scale` pre-armor.
* Crits need: full charge, airborne with `fall_distance > 0`, **not**
  sprinting (release sprint + jump, swing on the way down).

## 7. Lag model

* **Uplink** (your inputs/attack packets): per-packet delay via a
  **fractional accumulator** — mean delay exactly `up_ms/50` ticks, realized
  as mostly 0-tick packets with occasional 1-tick slips for sub-tick
  latencies (5–15 ms one-way). FIFO per player: packets never overtake
  (arrival clamped ≥ previous packet's arrival).
* **Downlink** (what observations/perceived opponent/client raycast see):
  analytic fractional delay `floor((t+1)f) − floor(tf)`, `f = down_ms/50` —
  same mean/density, no jitter.
* **Randomized episode ping** (default): RTT drawn per player from
  `[ping_rand_min_ms, ping_rand_max_ms]` (10–30) keyed by `cfg.seed` —
  rerolled every match/episode, reproducible per seed. Within a match the
  one-way latency **drifts as a bounded random walk** (≤0.5 ms/packet step,
  clamped to ±`ping_walk_bound_ms`, default ±2.5 ms ⇒ ≤5 ms total range).
* **Explicit jitter mode:** if a player is not in walk mode and
  `jitter_ms[p] > 0`, each uplink packet gets an independent uniform
  ±`jitter_ms` draw instead.
* `obs.up_ticks` = expected uplink delay in ticks (rounded mean);
  `obs.down_ticks` = this tick's realized downlink delay.

## 8. Observations (`SimObservation`) — reference

Build with `sim_observe(sim, player, &obs)` before each `sim_step`.

| Field | Meaning |
|---|---|
| `tick` | Tick about to be simulated |
| `self`, `opp` | `SimFighterState` snapshots as perceived by this player (downlink-delayed; exact current state if ping≈0/`full_observation`). `tick` inside each snapshot tells you its age |
| `client_yaw`, `client_pitch` | Own look direction including every mouse delta issued so far (instant local turn) |
| `client_attack_ticker`, `client_attack_scale` | Own client-side charge state (what a whiff/cooldown feels like locally) |
| `client_miss_time` | Ticks during which attack requests are suppressed (after a whiff) |
| `aim` | Relative aim vs the **perceived** opponent from `client_yaw/pitch` and perceived-self eye (see below) |
| `up_ticks`, `down_ticks` | Expected/realized lag in ticks (§7) |

`SimFighterState` fields: `tick, pos, vel, yaw, pitch, on_ground, sprinting,
health, attack_ticker, attack_scale, food_level, saturation, exhaustion,
damage_cooldown, hurt_time, no_jump_delay, last_hurt, food_tick_timer,
fall_distance, sword_durability, armor_durability[4] (head/chest/legs/boots),
dead`.

`SimAim` fields (all angles in degrees): `yaw_to_center/pitch_to_center`
(perfect-aim direction at hitbox mid-height), `yaw_err_center` /
`pitch_err_center` (signed, wrapped yaw), `angle_err_center` (true 3D angle),
same set for the closest point on the AABB (`*_closest`), `dist_eye_to_center`,
`dist_eye_to_aabb`, `hit_dist` (ray entry distance or −1), `crosshair_on_target`
(client-pick rule, hit < 3.0), `closest_point`, `hit_point`.
Aim errors are your per-tick aim-mistake signal for rewards/logging.

## 9. Events & hit breakdowns

`sim_step` returns the number of events this tick; they are in
`sim->events[0..sim->event_count)` (cleared every step — copy what you need).
Payload (`a,b,c,d` floats, `player` = actor unless noted):

| Event | player / other | a, b, c, d |
|---|---|---|
| `SIM_EV_CLIENT_HIT` | attacker / victim | client ticker before, client scale, eye→AABB dist, ray hit dist |
| `SIM_EV_CLIENT_MISS` | attacker / victim | ticker (0 after reset), client scale, yaw err to closest, pitch err |
| `SIM_EV_CLIENT_BLOCK` | attacker / victim | ground hit dist, entity hit dist (−1 if none) |
| `SIM_EV_CLIENT_SUPPRESSED` | attacker / victim | remaining missTime |
| `SIM_EV_SERVER_REJECT_RANGE` | attacker / victim | eye→AABB distance, limit (6.0), issued tick |
| `SIM_EV_HIT` | attacker / victim | issued tick; full breakdown in `sim->last_hit[attacker]` |
| `SIM_EV_HIT_NO_DAMAGE` | attacker / victim | total damage, victim `last_hurt`, victim damage cooldown, issued tick |
| `SIM_EV_KNOCKBACK` | **victim** / attacker | power, source yaw (0 for default), victim vel.x/z before. `flags&1` = default KB, `flags&2` = extra KB computed but *not synced* (partial-cooldown hit: victim does not move) |
| `SIM_EV_SPRINT_ON` | player / −1 | via: 1 = sprint key, 0 = double-tap |
| `SIM_EV_SPRINT_OFF` | player / −1 | via: 0 = stop rule, 2 = sprint-KB reset |
| `SIM_EV_FALL_DAMAGE` | victim / −1 | raw damage, fall distance, HP after |
| `SIM_EV_REGEN` | player / −1 | heal amount, saturation spent, HP after, saturation after |
| `SIM_EV_DEATH` | victim / killer | — |

`SimHitBreakdown` (`sim->last_hit[attacker]`, valid after a resolved hit):
`attack_scale, magic_boost, base_scaled, full_strength, crit,
knockback_attack, sweep` (flag only in 1v1), `total_damage, after_armor,
after_magic, health_before/after, took_full_damage, was_hurt,
vel_before_default, vel_after_default, vel_after_extra, extra_kb_power,
default_kb_power`.

Worked damage examples (this kit): full normal hit 10.0 → armor 3.0 → **1.08 HP**;
full crit 13.5 → 4.5225 → **1.6281 HP**; sprint full hit adds 0.5 extra KB
(default 0.4 applied first, each halving current velocity).

Cumulative stats on `Sim`: `stats_hits/crits/whiffs/swings/server_rejected/
blocked_by_cooldown/damage_dealt/fall_damage_taken[2]`, plus `over`, `winner`
(−1 none), `death_tick`, `tick` (completed ticks; `sim_tick()` accessor).

## 10. Helpers (`swordsim.h`)

| Function | Use |
|---|---|
| `sim_input_default()` | Zeroed input (call before setting fields) |
| `sim_sensitivity_factor(sens)` | `((sens·0.6+0.2)³)·8` |
| `sim_yaw_per_count(sens)` / `sim_pitch_per_count(sens)` | Degrees per mouse count |
| `sim_look_delta_to_counts(sens, dyaw_deg, dpitch_deg, &dx, &dy)` | Desired turn (deg) → raw counts for `SimInput` |
| `sim_wrap_degrees(a)` | Wrap to [−180, 180) |
| `sim_vec_look(yaw, pitch, &v)` | Vanilla view vector |
| `sim_compute_aim(eye, yaw, pitch, target_feet, &aim)` | Relative aim for any eye/target snapshot |
| `sim_eye_pos(state)`, `sim_hitbox_center(feet)` | Geometry shortcuts |
| `sim_dist_to_player_aabb(pt, feet)` | Eye/point → hitbox distance |
| `sim_raycast_player(eye, dir, feet, &hit)` | Client pick ray (max 4.5), −1 on miss |
| `sim_mth_sin/cos(rad)` | Vanilla lookup-table trig (used internally for KB/move dirs) |
| `sim_teleport(sim, p, pos, yaw, pitch)` | Reset a fighter (also fixes pre-tick perception snapshots) |
| `sim_set_velocity(sim, p, vel)`, `sim_debug_set_health(sim, p, hp)` | Test/debug seeding |

Aiming at a predicted future opponent position: compute the aim point
(e.g. `opp.pos + opp.vel * lead_ticks`, raised to your `aim_center_height`),
call `sim_compute_aim(your_eye, client_yaw, client_pitch, aim_feet, &aim)`,
then convert `aim.yaw_err_center/pitch_err_center` with
`sim_look_delta_to_counts`. (See `src/bots.c` for a complete implementation.)

## 11. Determinism, logging & replay

* **Contract:** same effective config (ping/sens/dist — *not* `seed` alone)
  + same input sequence ⇒ identical trajectory and identical log bytes.
  `seed` re-enters only via the randomized-ping draw (becomes part of the
  effective config) and CLI bot policies. Match ids are config-derived
  (no time), so reruns never differ by timestamp.
* Log (when enabled): header `#` lines (config incl. drawn ping + walk
  flags, gear, spawn) followed by per-tick `T` lines containing the exact
  issued inputs (`IN keys=… atk=… mdx=%.17g mdy=%.17g`), server-applied
  inputs, full state, relative aim vs perceived opponent, and interleaved
  `E` event lines + `# SUMMARY` footer. Format details: `README.md`.
* Replay from CLI: `./swordsim --replay match-<id>.txt`
  (add `--replay-log out.txt` to also write the replayed log for diffing;
  byte-identical if inputs/header untouched). Replay restores ping draws
  and walk mode from the header — don't edit header lines.
* For RL: set `log_enabled=false` (file I/O per tick otherwise dominates).
  Episodes are cheap to reset: `sim_destroy` + `sim_create` with a new
  `seed` (new ping draw, fresh state) — vary `seed` per episode to reroll
  latency and prevent overfitting to one ping.

## 12. CLI (`src/main.c`)

```
./swordsim [--seed N] [--ping-a MS] [--ping-b MS] [--jitter-a MS] [--jitter-b MS]
           [--sens-a F] [--sens-b F] [--skill-a F] [--skill-b F]
           [--dist F] [--max-seconds F] [--log PATH | --no-log]
           [--no-random-ping] [--quiet]
./swordsim --replay FILE [--replay-log PATH]
```

Defaults: seed 1, randomized ping 10–30 ms (unless `--ping-*` given),
sens 0.5, skill 0.55, dist 26, 180 s timeout. Exit codes: `0` decided
match, `3` draw/timeout, `2` usage/IO error.

## 13. Thread safety & performance

* One `Sim` is driven by one thread at a time (**not** thread-safe);
  independent `Sim` instances are independent — use one per thread.
  The lazily-built `Mth` sine table is the only shared state (same values
  written; avoid concurrent first-use from multiple threads to be strict).
* No allocation in the step loop (fixed packet queues/snapshot rings in
  `Sim`); a full match runs in tens of ms. With logging on, fflush per tick
  makes file I/O the bottleneck.

## 14. Limitations (known, documented)

* Single authoritative world: client prediction is modeled as instant
  client yaw/charge + post-move own eye; remote opponents are delayed
  snapshots, not interpolated `RemotePlayer`s. Server position-snapping/
  rubber-band corrections are not simulated (positions are unified).
* Flat infinite ground plane: no blocks, walls, step-up, fluids, or chunks.
  Player–player contact is a positional push-apart (vanilla: shape collision).
* Double-tap sprint arming is an edge-based equivalent of `LocalPlayer`'s
  one-tick-offset logic; outcomes match in normal play.
* Sweep attack is computed and logged but has no extra targets in 1v1.
* Full formula source map: `README.md` ("Known simplifications" section).

## 15. Troubleshooting

| Symptom | Likely cause |
|---|---|
| Swings do nothing | Check in order: `client_miss_time` (whiff lockout), `client_attack_scale` (weak hits still send), `aim.crosshair_on_target` (raycast vs perceived opp, < 3.0), server reject (> 6.0 eye→AABB at arrival), damage-cooldown block (`SIM_EV_HIT_NO_DAMAGE`) |
| Sprint never engages | Forward must be held the same tick (sprint key alone does nothing); food > 6; not after a sprint-KB until sprint/forward released |
| Ping not what I set | Effective values are in `sim->cfg` after create (draws applied). Explicit `ping_ms`/`up_ms`/`down_ms` beat randomization; `--no-random-ping` disables draws entirely |
| Log file not found | Auto-logs go to the **current working directory** as `./match-<config-hash>.txt` (with `-1` suffix on collision); check `sim->log_filename` |
| Replay diverges | Header was edited, or replay config differs — replay restores ping/walk/sens/dist from the header; compare with `--replay-log` + diff to find the first divergent tick |
| Bots/policy aim lags | Observations are downlink-delayed by design; lead the perceived opponent (`vel × (up_ticks+1)`) and aim from `client_yaw`, as in `src/bots.c` |

---

## 16. Recipes cookbook

Copy-paste patterns. Unless stated otherwise, snippets assume this per-tick
skeleton (start **fresh every tick** — fields you don't set are `false`/`0`):

```c
SimObservation obs;
sim_observe(sim, me, &obs);            /* me = 0 or 1 */
SimInput in = sim_input_default();     /* fresh input this tick */
/* ... set fields below ... */
sim_step(sim, in0, in1);               /* in0/in1 = both players' inputs */
```

### 16.1 Movement at a glance

| You want | Set fields | Notes |
|---|---|---|
| Sprint forward | `forward + sprint` | Fastest ground movement. Sprint only engages **while W is held** |
| Walk forward | `forward` | No sprint multiplier |
| Sprint-jump | `forward + sprint + jump` | One-tick jump with sprint boost (+0.2 along look) if on ground |
| Jump only | `jump` | Vertical hop in place; no sprint boost without sprinting |
| Move back | `back` | Sprint never engages while backing up |
| Strafe left / right | `left` / `right` | Add `forward` too for diagonal (normalized by the engine) |
| Stop | *(nothing)* | Friction stops you within a few ticks |
| Sneak (slow) | `shift` (+ direction) | ×0.3 speed; also cancels sprint |

### 16.2 Sprint forward

```c
/* one tick of sprint-forward: */
in.forward = true;
in.sprint = true;   /* only counts because forward is also true this tick */

/* keep sprinting: repeat the two lines EVERY tick you want to sprint.
   Releasing forward (W) drops sprint immediately, even if sprint stays held. */
```

### 16.3 Jumps

```c
/* sprint-jump (e.g. gap-closing or crit setup): */
in.forward = true; in.sprint = true; in.jump = true;

/* hop in place: */
in.jump = true;

/* NOTES:
   - Jump only fires on the ground and after the 10-tick no-jump landing delay.
   - Holding jump re-jumps on landing; pulse it (set one tick) for a single hop.
   - Sprint-jump adds a small forward boost along your facing direction. */
```

### 16.4 Backpedal, strafe, stop

```c
in.back = true;                 /* walk backward (no sprint while backing up) */
in.left = true;                 /* strafe left (relative to facing) */
in.right = true;                /* strafe right */
in.forward = true; in.left = true;  /* diagonal forward-left */

/* stop: set nothing this tick (fresh SimInput). Momentum decays by friction. */
```

### 16.5 Attacking

```c
/* basic swing: only when charged and the crosshair is on the perceived opponent */
if (obs.client_attack_scale > 0.9f && obs.aim.crosshair_on_target)
    in.attack = true;

/* NOTES:
   - attack_scale > 0.9 = "full strength" (sprint-KB/crit eligible).
     Scale reaches 1.0 twelve ticks after your last swing.
   - Swinging at nothing costs you: charge resets and 10 ticks of miss-time
     where attack requests are ignored. Don't spam into empty air.
   - A swing still has to pass the server range check on arrival
     (eye->hitbox <= 6.0 at ping 0-scale) and the victim's damage cooldown
     (20 ticks, stronger hits overwrite) — see "did it land?" in 16.7. */
```

**Sprint-hit (knockback attack):** keep `forward+sprint` held and swing at
full charge in range — the hit carries **+0.5 extra knockback** and turns
your sprint off (re-press sprint/forward to re-engage).

**Jump-crit:** release sprint, jump, and swing *while falling* at full charge:

```c
/* rising phase: get airborne without sprinting */
in.forward = true; in.jump = true; in.sprint = false;
/* falling phase (check each tick): */
if (!obs.self.on_ground && obs.self.fall_distance > 0.0f &&
    !obs.self.sprinting && obs.client_attack_scale > 0.9f &&
    obs.aim.crosshair_on_target)
    in.attack = true;   /* crit: 1.5x base damage */
```

### 16.6 Aiming

```c
/* turn to face the opponent's hitbox centre (errors are signed degrees): */
double dx, dy;
sim_look_delta_to_counts(sim->cfg.sens[me],
                         obs.aim.yaw_err_center, obs.aim.pitch_err_center,
                         &dx, &dy);
in.mouse_dx = dx;   /* raw counts this tick */
in.mouse_dy = dy;

/* turn a fixed amount, e.g. 15 degrees right and 5 up, this tick: */
sim_look_delta_to_counts(sim->cfg.sens[me], 15.0f, -5.0f, &dx, &dy);
in.mouse_dx = dx; in.mouse_dy = dy;

/* no mouse fields set = keep looking the same way. Positive mouse_dy pitches down. */
```

To lead a moving opponent, aim at `opp.pos + opp.vel * lead_ticks` (raised to
your aim height) instead of `opp.pos` — pass that feet position to
`sim_compute_aim()` and use its errors. `src/bots.c` does exactly this.

### 16.7 Did I get hit? Did my attack land?

**Exact, same-tick (check right after the `sim_step` call):** scan the events
array (it is cleared on the next step):

```c
static int was_hit_this_tick(const Sim *sim, int me) {
    for (int i = 0; i < sim->event_count; i++) {
        const SimEvent *e = &sim->events[i];
        if (e->type == SIM_EV_HIT && e->other == me) return 1; /* damaged */
    }
    return 0;
}
static int my_attack_landed(const Sim *sim, int me) {
    for (int i = 0; i < sim->event_count; i++) {
        const SimEvent *e = &sim->events[i];
        if (e->type == SIM_EV_HIT && e->player == me) return 1; /* resolved hit */
    }
    return 0;
}
```

Event meanings for combat outcomes: `SIM_EV_CLIENT_HIT` = your swing's
raycast connected and the packet was sent (resolves later);
`SIM_EV_HIT` = resolved damage (`e->player` = attacker, `e->other` = victim;
full numbers in `sim->last_hit[attacker]`, incl. `crit`,
`knockback_attack`, `total_damage`, `health_before/after`);
`SIM_EV_HIT_NO_DAMAGE` = attack arrived but the victim's damage cooldown
blocked it; `SIM_EV_SERVER_REJECT_RANGE` = out of range on arrival.
`SIM_EV_KNOCKBACK` has `player` = *victim*.

**Policy-legit (observation only, delayed by your downlink):**

```c
static float prev_hp = 20.0f;
/* each tick, after sim_observe: */
int i_got_hit = obs.self.health < prev_hp - 0.001f;  /* HP dropped since last obs */
prev_hp = obs.self.health;
int hurt_recently = obs.self.hurt_time > 0;          /* red-flash window (~10 ticks) */
```

**Am I…? quick checks from one observation:**

| Question | Check |
|---|---|
| Sprinting? | `obs.self.sprinting` |
| On ground / falling? | `obs.self.on_ground` / `!on_ground && obs.self.vel.y < 0` (`fall_distance > 0` = crit-eligible) |
| Attack charged? | `obs.client_attack_scale > 0.9f` (full strength), `>= 1.0f` (maximum) |
| Swing suppressed? | `obs.client_miss_time > 0` |
| Opponent in reach? | `obs.aim.dist_eye_to_aabb < 2.9 && obs.aim.crosshair_on_target` |
| Opponent behind me? | `obs.aim.angle_err_center > 90.0f` |
| Recently hurt? | `obs.self.hurt_time > 0 \|\| obs.self.damage_cooldown > 10` |

### 16.8 Complete policy skeleton (compiles as-is)

```c
#include <stdio.h>
#include "swordsim.h"

typedef struct { int strafe; float prev_hp; float sens; } Policy;

static void policy(const SimObservation *o, SimInput *in, Policy *st) {
    *in = sim_input_default();
    if (o->self.health < st->prev_hp) st->strafe = -st->strafe; /* react: flip strafe */
    st->prev_hp = o->self.health;

    double dx, dy;
    sim_look_delta_to_counts(st->sens, o->aim.yaw_err_center,
                             o->aim.pitch_err_center, &dx, &dy);
    in->mouse_dx = dx; in->mouse_dy = dy;

    if (o->aim.dist_eye_to_aabb > 2.2) in->forward = true;      /* close the gap */
    if (o->aim.dist_eye_to_aabb < 4.0) {                          /* strafe in the fight */
        if (st->strafe > 0) in->left = true; else in->right = true;
    }
    in->sprint = in->forward;                                   /* sprint only with W */
    if (o->client_attack_scale > 0.9f && o->aim.crosshair_on_target)
        in->attack = true;
}

int main(void) {
    SimConfig cfg = sim_config_default();
    cfg.seed = 7;
    cfg.log_enabled = false;
    Sim *sim = sim_create(&cfg);
    if (!sim) return 1;
    Policy p0 = { 1, 20.0f, sim->cfg.sens[0] };
    Policy p1 = { -1, 20.0f, sim->cfg.sens[1] };
    while (!sim->over && sim_tick(sim) < 20 * 180) {
        SimObservation o0, o1;
        sim_observe(sim, 0, &o0);
        sim_observe(sim, 1, &o1);
        SimInput i0, i1;
        policy(&o0, &i0, &p0);
        policy(&o1, &i1, &p1);
        sim_step(sim, i0, i1);
        if (was_hit_this_tick(sim, 0)) { /* P0 took a resolved hit this tick */ }
    }
    printf("winner=%d ticks=%ld\n", sim->winner, sim_tick(sim));
    sim_destroy(sim);
    return 0;
}
```

(`was_hit_this_tick` is defined in 16.7 — paste it above `main` to use it.)
