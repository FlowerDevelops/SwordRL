# Sword PvP Simulator — Minecraft 26.4 (C)

A fast, deterministic 1v1 **diamond-sword** simulator. Two fighters start
**26 blocks apart** on flat ground, 20 HP / food 20 / saturation 5.0, full
diamond armor (Protection IV + Unbreaking III everywhere), diamond sword
(Sharpness V + Unbreaking III), no shield/offhand/consumables. **One round,
to the death.**

Every damage/knockback/movement constant below was checked against the
deobfuscated **26.4** jars (`minecraft-common.jar` +
`minecraft-client-only.jar`, world_version 5136, protocol 778) decompiled
with CFR — LivingEntity, Player, Entity, CombatRules, Items, ToolMaterial,
ArmorMaterials, FoodData, MouseHandler, ClientInput, KeyboardInput,
LocalPlayer, MultiPlayerGameMode, Minecraft.startAttack,
ServerGamePacketListenerImpl.handleAttack, AttackRange, Mth.

## Build & run

```sh
make            # needs a C11 compiler (cc/gcc/clang); note: `make test` is built with -UNDEBUG so asserts stay live
make test
./swordsim --seed 1
./swordsim --seed 7 --skill-a 0.2 --skill-b 0.9 --ping-a 120 --ping-b 40 --jitter-a 15
./swordsim --replay ./match-<id>.txt
```

A full match (~800 ticks) runs in ~30 ms. Two demo bots (raw-mouse-count
aim, sprint/KB attacks, crit jumps) play by default; `--skill-*` 0..1 tunes
aim noise, reaction delay, lead, attack-scale threshold and crit frequency.

## Controlling fighters (RL / wrapper API)

Plain structs, no callbacks required unless you want them (`include/swordsim.h`):

```c
SimConfig cfg = sim_config_default();
cfg.seed = 123; cfg.ping_ms[0] = 80; cfg.ping_ms[1] = 30;
cfg.jitter_ms[1] = 10;                       /* uplink +/- ms, seeded */
Sim *sim = sim_create(&cfg);                 /* log -> ./match-<id>.txt */

while (!sim->over) {
    SimObservation o0, o1;
    sim_observe(sim, 0, &o0); sim_observe(sim, 1, &o1);
    SimInput in0 = my_policy(o0), in1 = my_policy(o1);   /* keys + RAW mouse counts + attack */
    sim_step(sim, in0, in1);
}
```

* `SimInput` — `forward/back/left/right/jump/sprint/shift`, `attack`, and
  `mouse_dx/mouse_dy` in **raw accumulated counts**, exactly what
  `MouseHandler.turnPlayer` consumes: `yaw += dx * ((sens*0.6+0.2)^3 * 8) * 0.15`
  (pitch the same, clamped ±90). This is the action space real aim-assist /
  ML-anticheat detectors look at, and the log records it every tick.
  Helpers: `sim_look_delta_to_counts(sens, dyaw_deg, dpitch_deg, ...)`,
  `sim_yaw_per_count(sens)`.
* `SimObservation` — what a real client would know: own state and opponent
  state **delayed by the downlink**, instant client yaw/pitch/ticker, and
  `aim` (relative aim vs the *perceived* opponent: yaw/pitch to hitbox
  center and to closest point, signed errors, 3D angle error, eye→AABB and
  eye→center distances, crosshair-on-target, ray hit distance).
  Set `cfg.full_observation = true` for god-mode state.
* Or use the callback form: `sim_run_match(sim, botfn0, ctx0, botfn1, ctx1, max_ticks)`
  (see `src/bots.c` for a complete example bot).
* Per-tick event breakdowns: `sim->events[]` and `sim->last_hit[attacker]`
  (scale, crit/sprint-KB flags, total/after-armor/after-magic damage,
  victim velocity before/after each knockback application).

## Lag model ("lag simulators")

* Per-player RTT (`ping_ms`, or explicit `up_ms`/`down_ms`). **Randomized
  episode ping (default on):** if a player's ping is unspecified, an RTT is
  drawn per player from **[10, 30] ms** using `cfg.seed` as the episode seed
  (rerolled every match) — same seed ⇒ same ping ⇒ same output; different
  episode seeds ⇒ different in-range latencies, so trained models can't
  overfit one latency. Within a match the one-way latency only **drifts as a
  bounded random walk** (≤0.5 ms/step, hard-clamped to **±2.5 ms** of base,
  default `ping_walk_bound_ms`), so total latency range within a match is
  **≤5 ms** — no per-packet jumps. Explicit `ping_ms`/`up_ms`/`down_ms`
  always win (`--no-random-ping` / `ping_randomize=false` for exact fixed
  latency; `ping_walk[p]=true` forces bounded drift even then). Sub-tick
  latencies (10–30 ms RTT = 5–15 ms one-way at 20 TPS) are realized with a
  fractional accumulator: mean delay is exactly `ms/50` ticks, expressed as
  mostly 0-tick packets with occasional consistent 1-tick slips (downlink
  uses the analytic form `floor((t+1)f) − floor(tf)`), FIFO per player (TCP
  order preserved — arrival clamped to ≥ previous packet).
* Uplink: per-packet jitter `±jitter_ms`. **Determinism:** all engine RNG
  (jitter, unbreaking, KB reroll) is seeded by a hash of the ping/sens/dist
  config only — `cfg.seed` does not affect the trajectory (in the CLI it
  only seeds the demo bots, i.e. varies the inputs). Same inputs + same
  ping config ⇒ byte-identical trajectory and log, every run; the match id
  in the filename/header is likewise config-derived, never time-based.
  (Unit test 13 asserts seed-independence under jitter; `--replay` asserts
  log-level identity.)
  Input packets (keys+mouse) and attack packets queue separately in issue
  order. Attack packets are **client-raycast at issue time** against the
  opponent snapshot as perceived through the downlink, then on arrival the
  server re-validates with vanilla's rule and only then applies damage/KB.
* Downlink: observations/perceived opponent/client raycast targets are
  snapshots from `down_ticks` ago (fixed; uplink carries the jitter here).
  At 0 ping everything degenerates to exact current state.

## Tick order (per `sim_step`, tick t)

Phases mirror the real client/server split — client attacks *after* moving,
server resolves packets *before* moving:

1. Enqueue this tick's input packets (keys + rotation together).
2. Server delivery P0, P1 (tick start): due packets in FIFO order —
   rotations/keys applied, attack packets resolved now (range: eye→AABB
   ≤ 3.0+0+3.0 buffer = 6.0; then `Player.attack`).
3. Movement ticks P0, P1 (counters, deadband, sprint logic on delivered
   keys, input shaping, jump, `travelInAir` move/gravity/drag, land/fall,
   food tick), then player AABB push-apart.
4. Client attack phase P0, P1: mouse counts applied to *client* yaw/pitch;
   if `attack`: missTime gate → raycast from the **post-move** own eye along
   client look vs the perceived (downlink-delayed) opponent — hit (< 3.0
   filter, before ground) queues the attack packet (resolves at a later
   tick's phase 2; at 0 ping, next tick) and resets the *client* ticker;
   ground-first is a BLOCK swing (no packet, ticker kept); otherwise MISS
   (`missTime=10`, client ticker reset).
5. Client tickers/missTime advance, end-of-tick snapshots, tick log lines.

### Damage & knockback — the exact 26.4 pipeline

* Sword: attack-damage attr 1.0 + (3.0 baseline + 3.0 diamond) = **7.0**;
  attack-speed attr 4.0 − 2.4 = **1.6** ⇒ charge delay **12.5 ticks**;
  `scale = clamp((ticker+0.5)/12.5, 0, 1)`; full strength = scale > 0.9.
* Sharpness V damage effect (`sharpness.json`): 1.0 + 0.5·(5−1) = **+3.0**.
  `magicBoost = scale·3.0`; `base = 7·(0.2 + 0.8·scale²)`; crit (full,
  `fallDistance>0`, airborne, **not sprinting**) ⇒ `base × 1.5`;
  `total = base + magicBoost`. Full hit = **10.0**, full crit = **13.5**.
* `hurtServer`: if `damageCooldownTime > 10` and `damage ≤ lastHurt` → no
  damage at all (and no default KB), else partial `(damage − lastHurt)` with
  **no default knockback**; otherwise full hit sets cooldown 20, hurtTime 10.
* Armor (`CombatRules`, armor 20, toughness 8): factor `2 + 8/4 = 4`,
  `realArmor = clamp(20 − dmg/4, 4, 20)`, `dmg × (1 − realArmor/25)`.
  Protection (`getDamageAfterMagicAbsorb`, EPF 16): `× (1 − 16/25) = ×0.36`.
  ⇒ full hit **10.0 → 3.0 → 1.08 HP**; full crit **13.5 → 4.5225 → 1.6281 HP**.
* Default KB (only on took-full-damage): `knockback(0.4, attackerPos − victimPos)`.
* Extra KB (only `wasHurt`): `(ATTACK_KNOCKBACK 0 + KB-enchant 0)/2` plus
  **+0.5 if sprinting && full-charge**; direction from attacker yaw via the
  vanilla `Mth.sin/cos` lookup table; attacker velocity ×0.6 horizontally
  and sprint cleared (HKB/sprint-reset). Gating subtlety, modeled exactly:
  `hurtServer` only calls `markHurt()` (syncVelocity) on a *took-full-damage*
  hit, and `Player.causeExtraKnockback` only sends the
  `ClientboundSetEntityMotionPacket` that moves the victim's client when
  syncVelocity is set — so on a partial-cooldown hit the extra KB is computed
  server-side (`EXTRA_UNSYNCED` in the log) but does not move the victim.
* Fall damage: `fall` is in the **`bypasses_armor`** tag (26.4
  `data/minecraft/tags/damage_type/bypasses_armor.json`) — no armor absorb
  and no armor durability loss; Protection still applies (`bypasses_enchantments`
  is sonic_boom only), so a raw fall hit `N` lands for `N × 0.36` here.
  Fall distance accumulates *actual* post-collision travel.
* `knockback(power, xd, zd)`: `power ×= (1 − KB-resistance[=0])`; direction
  normalized (degenerate ⇒ vanilla-style random reroll, seeded);
  `vel = (vx/2 − dx, onGround ? min(0.4, vy/2 + power) : vy, vz/2 − dz)`.
* Exhaustion: +0.1 when your attack lands, +0.1 when you're hit by a player
  attack (`player_attack.json`), regen spends saturation per `FoodData.tick`
  (every 10 ticks at food 20: heal `min(sat,6)/6`, add that much exhaustion;
  exhaustion > 4 drains 1 saturation or 1 food). Sprinting itself adds no
  exhaustion in 26.4.
* Unbreaking III durability is rolled per point (sword p=0.75/hit landed
  point; armor p=0.2/point, `max(1, dmg/4)` points per piece per hit) and
  logged; broken pieces stop contributing armor/toughness/EPF (sword break
  falls back to base 1.0/4.0).

### Movement

Input shaping exactly per `KeyboardInput` + `LocalPlayer.modifyInput`:
move vector (left +, forward +) normalized → ×0.98 (×0.3 sneaking) →
square-movement correction. `travelInAir`: ground speed = movement-speed
attr (0.1, ×1.3 sprinting via ADD_MULTIPLIED_TOTAL) used when friction
0.6 is not > 0.6; air control 0.02 / 0.026 sprinting (`Player.getFlyingSpeed`);
move, then gravity −0.08, then horizontal ×(0.6·0.91) or ×0.91 airborne,
vertical ×0.98. Jump strength 0.42, sprint-jump adds 0.2 along look yaw,
`noJumpDelay` 10. Sprint: sprint key, or double-tap W within the 7-tick
`sprintWindow`; **the sprint input only applies while W (forward impulse)
is held** — sprint key alone or with only strafing never sprints, and
releasing W drops sprint that same tick (`LocalPlayer.shouldStopRunSprinting`
/ `hasForwardImpulse`; unit test 14). Also cancelled by back/shift/food ≤ 6,
and by landing a sprint-KB hit until the sprint key/forward is released. Fall damage per
`calculateFallDamage`: `floor(fall + 1e-6 − 3)`, through the same armor
pipeline (no KB). Player deadband: horizontal speed² < 9e-6 ⇒ zeroed,
|vy| < 0.003 ⇒ zeroed. Attack tickers start at 9999 (full charge, as after
the walk-in from spawn) and increment every tick.

## Match log (`./match-<id>.txt`)

Written live during `sim_step` (disable with `log_enabled=false` /
`--no-log`; `--log PATH` overrides; auto path never clobbers an old log).
Header `#` lines: seed, start distance, sens, ping/up/down/jitter, gear,
spawn state. Then per tick, per player:

```
T <tick> P<p> IN keys=<mask FWD1 BACK2 LEFT4 RIGHT8 JUMP16 SPRINT32 SHIFT64> atk=<0/1> mdx=<raw counts %.17g> mdy=<...>
  SRV keys=<mask> mdx=<counts actually applied by server this tick> mdy=<...>
  ST x= y= z= vx= vy= vz= yaw= pitch= ground= sprint= hp= food= sat= exh= ticker= scale= dmgcd= hurttime= nojump= fall= sworddur= armordur=h,c,l,b
  AIM yawC= pitchC= errYawC= errPitchC= angleErrC= yawCl= pitchCl= errYawCl= errPitchCl= angleErrCl= distCenter= distAABB= crosshair= hitDist=
      oppPerc={x,y,z,vx,vy,vz,yaw,pitch,hp,snapshotTick} client={yaw,pitch,ticker,scale,missTime}
```

`AIM` is always **relative aim**: signed yaw/pitch error to the perceived
opponent's hitbox center (`C`) and closest point (`Cl`) — your aim mistakes,
quantified every tick. Interleaved `E …` event lines, in phase order:
`CLIENT_HIT/MISS/BLOCK_GROUND/SUPPRESSED`, `SERVER_REJECT_RANGE`,
`HIT` (full breakdown incl. velocities around both KB applications),
`HIT_NO_DAMAGE`, `KNOCKBACK DEFAULT/EXTRA`, `FALL_DAMAGE`, `REGEN`,
`SPRINT_ON/OFF … via=`, `DEATH`. `# SUMMARY` footer: winner, per-player
hits/crits/whiffs/swings/rejections/cooldown-blocks/damage/final state.

**Recreation:** the header + `IN` records are sufficient —
`./swordsim --replay match-<id>.txt` re-feeds the recorded inputs through
the same seed/config and reproduces winner/tick/HP/hits exactly (verified).
Key masks: bits above. Server-applied (`SRV`) records show lag effects.

## Files

| File | What |
|---|---|
| `include/swordsim.h` | public API + verified constants |
| `src/swordsim.c` | engine (server-authoritative tick, lag queues, logging) |
| `include/bots.h`, `src/bots.c` | demo bots (raw-count aim policy) |
| `src/main.c` | CLI + `--replay` |
| `tests/test_sim.c` | asserts vs hand-computed 26.4 values (damage 1.08/1.6281, KB 0.4→0.7 chain, cooldown window + partial-hit KB gating, fall armor-bypass, mouse conversion, lag tick, sprint speed, jump apex, death) |

## Known simplifications (read before claiming bit-perfection)

The *authoritative formulas* above are the decompiled 26.4 ones and are
unit-tested. These modeling choices are deliberate and documented rather
than silent:

* **Client prediction** is modeled as delayed snapshots for perception and
  the instant-turn client yaw; there is no per-client reconciled copy of
  your own body (with 0 ping they coincide). This matches how 26.4 actually
  splits authority: `ServerPlayer` never simulates its own position from
  `xxa/zza` (no server `applyInput` movement) — positions arrive via
  `handleMovePlayer`/`absSnapTo`, sprint via `START/STOP_SPRINTING` command
  packets, onGround/fallDistance from client-reported deltas. So the
  trajectory authority in vanilla *is* the client sim we run, delayed;
  the server-side sprint recomputation on delivered keys mirrors the
  client's `LocalPlayer` rules, and the hit-sprint-reset lasts until
  sprint/forward release (client flag toggles off locally in
  `MultiPlayerGameMode.attack` → `causeExtraKnockback`, same as here).
* Downlink delay is a fixed tick count (jitter lives on the uplink).
* Flat infinite ground plane y=0 (no blocks/walls/fluids/climbing);
  player–player contact is a positional push-apart (vanilla pushes via
  velocity). Sweep attack is computed/logged but has no extra targets 1v1.
* `Mth` table, float damage/yaw arithmetic, and tick-phase ordering follow
  the jar; netty/render interpolation timing of a real client is not
  reproduced bit-for-bit.
