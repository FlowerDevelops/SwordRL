/*
 * swordsim.h - 1v1 diamond-sword PvP simulator, Minecraft 26.4 vanilla rules.
 *
 * Every constant/formula below was checked against the deobfuscated 26.4
 * client/common jars (LivingEntity, Player, Entity, CombatRules, Items,
 * ToolMaterial, ArmorMaterials, FoodData, MouseHandler, ClientInput,
 * KeyboardInput, LocalPlayer, MultiPlayerGameMode, Minecraft.startAttack,
 * ServerGamePacketListenerImpl.handleAttack, AttackRange, Mth).
 * See ../README.md for the source-by-source list and the exact tick order.
 *
 * Model in one paragraph: one authoritative "server" world ticked at 20 TPS.
 * Each fighter is driven per-tick through SimInput (digital keys + RAW MOUSE
 * COUNTS, exactly the quantity a real client accumulatedeltas before
 * MouseHandler.turnPlayer). Inputs and attack packets travel through
 * configurable up/down lag queues (fractional-tick delay model; see
 * SimConfig for randomized episode ping). Attack packets are client-raycast
 * after the tick's movement against the opponent position *as perceived
 * through the downlink delay*, then re-validated on arrival by the server
 * range check, then resolved with Player.attack() / LivingEntity.hurtServer()
 * semantics (damage cooldown window, default knockback 0.4, extra sprint
 * knockback, crits, cooldown scaling, armor/toughness/protection math,
 * food/saturation/regen). See DOCS.md for the full interface guide.
 */
#ifndef SWORDSIM_H
#define SWORDSIM_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Verified 26.4 constants                                             */
/* ------------------------------------------------------------------ */
#define SIM_MC_VERSION "26.4"
#define SIM_TPS 20
#define SIM_PLAYERS 2

/* Player entity (EntityTypes.PLAYER defaults / Player.createAttributes) */
#define MC_PLAYER_HALF_WIDTH 0.3f     /* width 0.6     */
#define MC_PLAYER_HEIGHT     1.8f
#define MC_PLAYER_EYE        1.62f
#define MC_BASE_MOVEMENT_SPEED 0.1f   /* Player.createAttributes: (float)0.1 */
#define MC_SPRINT_MULT_TOTAL 0.3f     /* LivingEntity.SPEED_MODIFIER_SPRINTING, ADD_MULTIPLIED_TOTAL */
#define MC_GRAVITY           0.08     /* Attributes.GRAVITY default */
#define MC_JUMP_STRENGTH     0.42f    /* Attributes.JUMP_STRENGTH default */
#define MC_STEP_HEIGHT       0.6f     /* unused on flat ground, kept for reference */
#define MC_SAFE_FALL_DIST    3.0      /* Attributes.SAFE_FALL_DISTANCE default */
#define MC_ENTITY_RANGE      3.0      /* Attributes.ENTITY_INTERACTION_RANGE default (survival melee) */
#define MC_BLOCK_RANGE       4.5      /* Attributes.BLOCK_INTERACTION_RANGE default */
#define MC_AIR_DRAG          0.91f    /* travelInAir: computeModifiedFriction(0.91, 1.0) */
#define MC_VERT_DRAG         0.98f    /* travelInAir: computeModifiedFriction(0.98, 1.0) (not omnidirectional) */
#define MC_GROUND_FRICTION   0.6f     /* default Block friction */
#define MC_AIR_CONTROL_WALK  0.02f    /* Player.getFlyingSpeed(), not sprinting */
#define MC_AIR_CONTROL_SPRINT 0.026f  /* Player.getFlyingSpeed(), sprinting: 0.025999999f */
#define MC_SPRINT_WINDOW     7        /* Options.sprintWindow default (double-tap W) */
#define MC_MAX_HEALTH        20.0f
#define MC_START_FOOD        20
#define MC_START_SATURATION  5.0f     /* FoodData defaults */

/* Diamond sword: Items.DIAMOND_SWORD = sword(ToolMaterial.DIAMOND, 3.0f, -2.4f)
 * ToolMaterial.DIAMOND.attackDamageBonus = 3.0
 * -> ATTACK_DAMAGE modifier ADD_VALUE 3.0+3.0=6.0 on base 1.0  => 7.0
 * -> ATTACK_SPEED  modifier ADD_VALUE -2.4      on base 4.0  => 1.6          */
#define MC_SWORD_DAMAGE_ATTR 7.0f
#define MC_SWORD_SPEED_ATTR  1.6f
#define MC_ATTACK_DELAY_TICKS (20.0f / MC_SWORD_SPEED_ATTR) /* 12.5 */
#define MC_SHARPNESS5_BONUS  3.0f  /* sharpness.json: linear base 1.0 + 0.5/level above first => lvl5 = 3.0 */
#define MC_SWORD_ENCHANTED_DAMAGE (MC_SWORD_DAMAGE_ATTR + MC_SHARPNESS5_BONUS) /* 10.0 */

/* Full diamond armor: ArmorMaterials.DIAMOND makeDefense(boots3, legs6, chest8, helm3)
 * toughness 2.0/piece. Protection IV on all 4 pieces.                        */
#define MC_ARMOR_VALUE       20.0f
#define MC_ARMOR_TOUGHNESS   8.0f
#define MC_PROTECTION_EPF    16.0f    /* damage_protection: +level per piece, 4x4 */
#define MC_KNOCKBACK_RESIST  0.0f     /* diamond armor: no KB resistance */
/* Unbreaking III affects durability only; a fight never comes close to
 * breaking 1561-durability sword / 364-528 armor, but durability is still
 * decremented per vanilla probabilities (see README) and logged.            */

/* Knockback (LivingEntity.DEFAULT_KNOCKBACK / Player.attack) */
#define MC_DEFAULT_KB        0.4f
#define MC_SPRINT_EXTRA_KB   0.5f
#define MC_KB_ENCHANT_BONUS  0.0f     /* no Knockback enchantment in this kit */

/* Damage pipeline (CombatRules) */
#define MC_ARMOR_DIVIDER     25.0f
#define MC_DAMAGE_COOLDOWN   20       /* ticks set on a full hit */
#define MC_HURT_TIME         10
#define MC_FOOD_EXHAUSTION_HIT 0.1f   /* player_attack.json exhaustion 0.1; attack also 0.1 */

/* ------------------------------------------------------------------ */
/* Basic types                                                         */
/* ------------------------------------------------------------------ */
typedef struct { double x, y, z; } SimVec3;

/* One tick of control for one fighter. Plain data (no pointers) so it can be
 * produced by a C bot, an RL loop, a Python binding, etc. */
typedef struct {
    bool forward, back, left, right, jump, sprint, shift;
    bool attack;          /* request a swing this tick (client raycast decides) */
    double mouse_dx;      /* raw accumulated mouse counts this tick (GLFW pixels) */
    double mouse_dy;      /* positive = mouse moved down (pitch down), as in vanilla */
} SimInput;

/* Full snapshot of a fighter (used for authoritative state and for the
 * delayed "perceived" copies handed to controllers). */
typedef struct {
    long tick;            /* tick this snapshot was taken at */
    SimVec3 pos;          /* feet-center position */
    SimVec3 vel;          /* delta movement (blocks/tick) */
    float yaw;            /* degrees. 0 = +Z (south), 90 = -X (west/right-hand side facing south) */
    float pitch;          /* degrees. -90 = straight up, +90 = straight down */
    bool on_ground;
    bool sprinting;
    float health;         /* 0..20 */
    int attack_ticker;    /* ticks since last attack (attackStrengthTicker) */
    float attack_scale;   /* getAttackStrengthScale(0.5f) for the diamond sword */
    int food_level;       /* 0..20 */
    float saturation;
    float exhaustion;
    int damage_cooldown;  /* damageCooldownTime */
    int hurt_time;        /* hurtTime */
    int no_jump_delay;    /* LivingEntity.noJumpDelay */
    float last_hurt;      /* LivingEntity.lastHurt (damage-cooldown window memory) */
    int food_tick_timer;  /* FoodData.tickTimer */
    double fall_distance;
    int sword_durability;
    int armor_durability[4]; /* head, chest, legs, boots */
    bool dead;
} SimFighterState;

/* Relative-aim geometry: where a fighter is aiming vs where the opponent
 * actually is. Computed against whichever opponent snapshot you pass in
 * (perceived/delayed in Observation, true in the log). */
typedef struct {
    float yaw_to_center;     /* yaw that would center the opponent hitbox mid-height */
    float pitch_to_center;
    float yaw_err_center;    /* wrapped: yaw_to_center - current yaw, degrees */
    float pitch_err_center;  /* pitch_to_center - current pitch, degrees */
    float angle_err_center;  /* 3D angle between look vector and dir to center, degrees */
    float yaw_to_closest;    /* yaw to closest point on opponent AABB */
    float pitch_to_closest;
    float yaw_err_closest;
    float pitch_err_closest;
    float angle_err_closest;
    double dist_eye_to_center;
    double dist_eye_to_aabb; /* 0 when eye inside box */
    double hit_dist;         /* ray entry distance, -1 on miss */
    bool crosshair_on_target;/* client-pick rule: ray hits AABB and hitDist < ENTITY_INTERACTION_RANGE */
    SimVec3 closest_point;
    SimVec3 hit_point;
} SimAim;

/* What a controller sees for one fighter. `self`/`opp` are delayed by this
 * player's downlink (or exact current state when ping=0 / full_observation).
 * `client_yaw/pitch` are the fighter's own instantly-applied turn state
 * (a real client turns immediately; only the server copy lags). */
typedef struct {
    long tick;
    SimFighterState self;
    SimFighterState opp;
    float client_yaw, client_pitch;
    int client_attack_ticker;
    float client_attack_scale;
    int client_miss_time;
    SimAim aim;              /* relative aim vs perceived opponent, FROM client yaw, eye from perceived self */
    int up_ticks;            /* current expected uplink delay (ticks) */
    int down_ticks;          /* current expected downlink delay (ticks) */
} SimObservation;

typedef enum {
    SIM_EV_NONE = 0,
    SIM_EV_CLIENT_HIT,       /* client raycast hit; attack packet queued */
    SIM_EV_CLIENT_MISS,      /* swing and miss: missTime=10, client ticker reset */
    SIM_EV_CLIENT_BLOCK,     /* ray hit ground first: swing, no packet, no ticker reset */
    SIM_EV_CLIENT_SUPPRESSED,/* attack requested during missTime: nothing happens */
    SIM_EV_SERVER_REJECT_RANGE,
    SIM_EV_HIT,              /* server resolved a connecting hit (full breakdown in Sim.last_hit) */
    SIM_EV_HIT_NO_DAMAGE,    /* server: hurtServer returned false (invulnerability window) */
    SIM_EV_KNOCKBACK,        /* one knockback() application (default or extra-sprint) */
    SIM_EV_FALL_DAMAGE,
    SIM_EV_REGEN,            /* food-tick heal */
    SIM_EV_DEATH,
    SIM_EV_SPRINT_ON,
    SIM_EV_SPRINT_OFF
} SimEventType;

typedef struct {
    SimEventType type;
    long tick;
    int player;   /* actor (attacker for HIT/KNOCKBACK_EXTRA source, victim for KNOCKBACK hmm: see README) */
    int other;
    float a, b, c, d; /* type-specific payload, documented in README */
    int flags;        /* bit0 is_default_kb for KNOCKBACK events */
} SimEvent;

/* Full damage/KB breakdown of the most recent server-resolved hit per attacker */
typedef struct {
    bool valid;
    long tick;
    float attack_scale;
    float magic_boost;        /* scale * (enchanted-base) */
    float base_scaled;        /* base * (0.2+0.8*scale^2), before crit multiplier */
    bool full_strength;       /* scale > 0.9 */
    bool crit;
    bool knockback_attack;    /* sprinting && full */
    bool sweep;               /* would-be sweep flag (1 target: no extra effect) */
    float total_damage;       /* pre-armor total handed to hurtServer */
    float after_armor;
    float after_magic;
    float health_before, health_after;
    bool took_full_damage;    /* false inside the >10 damage-cooldown window */
    bool was_hurt;
    /* velocities of victim around each knockback() */
    SimVec3 vel_before_default, vel_after_default, vel_after_extra;
    float extra_kb_power;
    float default_kb_power;
} SimHitBreakdown;

/* ------------------------------------------------------------------ */
/* Configuration                                                       */
/* ------------------------------------------------------------------ */
typedef struct {
    uint64_t seed;            /* recorded in log header; CLI demo-bot seeding only.
                               * Engine trajectory does NOT depend on it: same inputs +
                               * same ping config => same output, always (see config_hash). */
    double start_distance;    /* blocks apart at spawn (default 26) */
    float sens[SIM_PLAYERS];  /* vanilla sensitivity option 0..1 (default 0.5) */
    int ping_ms[SIM_PLAYERS]; /* RTT; split evenly up/down unless overridden below (-1 = derive) */
    int up_ms[SIM_PLAYERS];   /* -1 = ping/2 */
    int down_ms[SIM_PLAYERS]; /* -1 = ping/2 */
    int jitter_ms[SIM_PLAYERS]; /* +/- uniform ms applied per packet (default 0) */
    /* Randomized episode ping (anti-overfitting for trained models): when
     * ping_randomize is set and a player's ping is unspecified (ping_ms==0
     * and up/down unset), an RTT is drawn per player from
     * [ping_rand_min_ms, ping_rand_max_ms] (default 10..30 ms) using cfg.seed
     * as the episode seed (rerolled every match/episode). Within a match the
     * one-way latency then only drifts as a bounded random walk of at most
     * ±ping_walk_bound_ms (default 2.5 ms, so total latency range <= 5 ms);
     * it does not jump around per packet. Same seed => same ping and drift
     * sequence => same output; different seeds => different in-range
     * latencies. Explicit ping_ms or up/down always take precedence (no draw
     * for that player). ping_walk[p] forces the bounded drift for a player
     * even with an explicit ping (used by --replay to restore walk mode). */
    bool ping_randomize;
    int ping_rand_min_ms;
    int ping_rand_max_ms;
    bool ping_walk[SIM_PLAYERS];
    double ping_walk_bound_ms;
    int max_ticks;            /* 0 = no limit (main/run_match stops anyway) */
    bool full_observation;    /* controllers see true state (god-mode / debugging) */
    bool log_enabled;         /* write per-tick log (default true) */
    char log_path[256];       /* "" = auto ./match-<id>.txt ; ignored if !log_enabled */
    char match_id[64];        /* "" = deterministic config-hash id (no time/seed) */
} SimConfig;

typedef struct {
    /* one packet travelling through a lag queue */
    long arrival_tick;
    long issued_tick;
    uint64_t seq;
    SimInput input;           /* for input packets */
    bool is_attack;
} SimPacket;

typedef struct {
    uint64_t rng_state;
    /* IRNG helpers are in the .c file; exposed state only for determinism checks */
    SimConfig cfg;
    long tick;
    bool over;
    int winner;               /* -1 none, else 0/1 */
    long death_tick;

    SimFighterState fighter[SIM_PLAYERS];       /* authoritative server state */
    SimFighterState init_state[SIM_PLAYERS];    /* spawn snapshot (perception before tick 0) */
    bool prev_forward[SIM_PLAYERS];
    /* server-side persistent key state (last delivered input packet) */
    SimInput srv_keys[SIM_PLAYERS];
    int srv_sprint_trigger[SIM_PLAYERS];
    bool srv_sprint_broken[SIM_PLAYERS];        /* set by sprint-KB, cleared on sprint-key release */

    /* client-side instantaneous turn/ticker per player */
    float client_yaw[SIM_PLAYERS], client_pitch[SIM_PLAYERS];
    int client_ticker[SIM_PLAYERS];
    int client_miss_time[SIM_PLAYERS];

    /* lag queues */
    double frac_acc[SIM_PLAYERS]; /* sub-tick latency carry (fractional ms/50 accumulator) */
    bool lag_walk_active[SIM_PLAYERS];
    double lag_walk_ms[SIM_PLAYERS]; /* current bounded-drift offset (one-way ms from base) */
    SimPacket queue_up[SIM_PLAYERS][4096];
    int q_up_head[SIM_PLAYERS], q_up_tail[SIM_PLAYERS];
    uint64_t packet_seq;

    /* snapshot ring for delayed perception: snaps[p][tick % 256] = state of p at that tick */
    SimFighterState snaps[SIM_PLAYERS][256];

    SimEvent events[128];
    int event_count;
    SimHitBreakdown last_hit[SIM_PLAYERS];

    /* cumulative stats */
    long stats_hits[SIM_PLAYERS], stats_crits[SIM_PLAYERS], stats_whiffs[SIM_PLAYERS];
    long stats_server_rejected[SIM_PLAYERS], stats_blocked_by_cooldown[SIM_PLAYERS];
    double stats_damage_dealt[SIM_PLAYERS];
    long stats_swings[SIM_PLAYERS];       /* client swings that sent a packet or missed */
    double stats_fall_damage_taken[SIM_PLAYERS];

    FILE *log;
    char log_filename[320];
    /* scratch for log formatting of the most recent client stage */
    float dbg_client_scale[SIM_PLAYERS];
} Sim;

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */
SimConfig sim_config_default(void);
void sim_config_apply_ping(SimConfig *cfg); /* fills up/down from ping where -1 */
Sim *sim_create(const SimConfig *cfg);      /* cfg NULL = defaults. NULL on OOM. */
void sim_destroy(Sim *sim);
long sim_tick(const Sim *sim);

/* Debug/reset helpers (also handy for RL episode resets) */
void sim_teleport(Sim *sim, int player, SimVec3 pos, float yaw, float pitch);
void sim_set_velocity(Sim *sim, int player, SimVec3 vel);
void sim_debug_set_health(Sim *sim, int player, float hp);

/* ------------------------------------------------------------------ */
/* Core step: feed one tick of inputs for BOTH players (may be called  */
/* directly by an RL loop). Returns event_count for this tick.        */
/* ------------------------------------------------------------------ */
int sim_step(Sim *sim, const SimInput in0, const SimInput in1);

/* Build the observation handed to player `p`'s controller for the NEXT
 * step about to happen (i.e. based on end-of-previous-tick state). */
void sim_observe(const Sim *sim, int player, SimObservation *obs);

/* Run a whole match with two bot callbacks. Bot fn signature: */
typedef void (*SimBotFn)(const SimObservation *obs, SimInput *in, void *ctx);
int sim_run_match(Sim *sim, SimBotFn bot0, void *ctx0, SimBotFn bot1, void *ctx1, long max_ticks);
/* returns winner (0/1) or -1 for draw/timeout */

/* ------------------------------------------------------------------ */
/* Aim / mouse helpers (vanilla formulas, usable by any controller)    */
/* ------------------------------------------------------------------ */
float sim_sensitivity_factor(float sens);          /* ((sens*0.6+0.2)^3) * 8  [MouseHandler] */
float sim_yaw_per_count(float sens);               /* factor * 0.15 degrees   [Entity.turn]  */
float sim_pitch_per_count(float sens);
/* Convert a desired look change (degrees, yaw positive = turn right/west) into raw counts. */
void sim_look_delta_to_counts(float sens, float dyaw_deg, float dpitch_deg, double *dx_counts, double *dy_counts);
float sim_wrap_degrees(float a);                   /* into [-180,180) */
void sim_vec_look(float yaw_deg, float pitch_deg, SimVec3 *out); /* Entity.calculateViewVector */
/* Aim of a viewer (eye/yaw/pitch) at target feet position (hitbox 0.6 x 1.8). */
void sim_compute_aim(SimVec3 eye, float yaw, float pitch, SimVec3 target_feet, SimAim *out);
SimVec3 sim_eye_pos(const SimFighterState *f);
SimVec3 sim_hitbox_center(SimVec3 feet);
/* Distance from a point to an AABB given by feet center (player size). */
double sim_dist_to_player_aabb(SimVec3 point, SimVec3 target_feet);
/* Client pick raycast: returns entry distance along ray (max 4.5) or -1. */
double sim_raycast_player(SimVec3 eye, SimVec3 dir, SimVec3 target_feet, SimVec3 *hit_point);
/* Vanilla Mth.sin/cos lookup-table replicas (used for KB/move directions). */
float sim_mth_sin(double radians);
float sim_mth_cos(double radians);

SimInput sim_input_default(void);

#ifdef __cplusplus
}
#endif
#endif /* SWORDSIM_H */
