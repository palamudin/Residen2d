// sim2d.c: freestanding C/Wasm SIMD128 core of Resident2d (no libc, no Emscripten).
//
// The 2D twin of src/sim.c. One deterministic scene of N spinning squares ("sprites") orbiting a
// central mass in a flat disk. State is structure-of-arrays in wasm linear memory:
//   px, py, vx, vy   moving state (16 B per sprite, the same 16 B the GPU-resident versions keep)
//   sz, sp, ph       size, spin rate, phase: derived from the sprite index by hash2d(); the CPU keeps
//                    them in arrays, the GPU versions recompute them from the index every frame.
// Paths (every one steps the same physics with the same SIMD128 math):
//   step16()  -> 16 B record per sprite: f32 x, y, angle, scale   (raw WebGPU, Pixi + C)
//   step8()   ->  8 B record per sprite: snorm16 x, y + unorm16 angle, scale (half the upload)
//   build_cmd() -> 320 B command packet for the GPU-resident versions (view, time, gameplay events)
// Draw order is the sprite index: a higher index is drawn on top (painter's order), so no sort is
// ever needed. Every renderer in Resident2d, from Canvas 2D to the compute rasterizer, agrees on it.

#include <wasm_simd128.h>

typedef unsigned int u32;

#define MAXN (1 << 20) /* 1,048,576 sprites on the CPU paths */
#define MAX_CMDS 8
#define EXPORT(name) __attribute__((export_name(#name)))

static float px[MAXN], py[MAXN], vx[MAXN], vy[MAXN];
static float sz[MAXN], sp[MAXN], ph[MAXN];
static float out[MAXN * 4] __attribute__((aligned(16))); /* 16 B per sprite */

/* Scene constants, shared bit-for-bit with the WGSL and JS versions (SCENE in index.html) */
#define G_GRAV 0.1f
#define SOFT 0.004f
#define WAVE 0.35f
#define SMAX 0.008f /* largest half-extent a sprite can reach (8 B record range) */

typedef struct {
  float x, y, radius, strength;
  float swirl, age, ttl, active;
  float vx, vy, pad0, pad1;
} Anomaly;

static Anomaly anomalies[MAX_CMDS];
static int active_cmds = 0;
static float director_next_t = 0.5f;
static u32 director_rng = 0x9E3779B9u;

/* 320-byte command packet (matches WGSL struct Cmd):
   [0..3]   t, dt, G, soft
   [4..7]   wave, u32 n, u32 flags (bit0 = cull, bits 8..15 = command count), u32 pad
   [8..11]  view: cx, cy, kx, ky   (clip = (p - c) * k)
   [12..15] W, H (pixels), pad, pad
   [16..79] 8 x (vec4 x, y, radius, strength · env ; vec4 swirl · env, progress, 0, 0) */
typedef union { float f[80]; u32 u[80]; } CmdFrame;
static CmdFrame cmd_frame __attribute__((aligned(16)));

EXPORT(maxn) int maxn(void) { return MAXN; }
EXPORT(out_ptr) float *out_ptr(void) { return out; }
EXPORT(cmd_ptr) float *cmd_ptr(void) { return cmd_frame.f; }
EXPORT(cmd_bytes) int cmd_bytes(void) { return (int)sizeof(CmdFrame); }
EXPORT(cmd_count) int cmd_count(void) { return active_cmds; }
EXPORT(field) float *field(int k) {
  static float *const f[7] = {px, py, vx, vy, sz, sp, ph};
  return (k >= 0 && k < 7) ? f[k] : 0;
}

#define S(x) wasm_f32x4_splat(x)
#define SI(x) wasm_i32x4_splat(x)

/* sin(2*pi*y) for any y, ~1e-6 abs error (same kernel as sim.c). */
static inline v128_t sin_turns(v128_t y) {
  y = wasm_f32x4_sub(y, wasm_f32x4_nearest(y));
  v128_t hi = wasm_f32x4_gt(y, S(0.25f)), lo = wasm_f32x4_lt(y, S(-0.25f));
  y = wasm_v128_bitselect(wasm_f32x4_sub(S(0.5f), y), y, hi);
  y = wasm_v128_bitselect(wasm_f32x4_sub(S(-0.5f), y), y, lo);
  v128_t x = wasm_f32x4_mul(y, S(6.28318530718f));
  v128_t x2 = wasm_f32x4_mul(x, x);
  v128_t p = S(2.7557319e-6f);
  p = wasm_f32x4_add(wasm_f32x4_mul(p, x2), S(-1.9841270e-4f));
  p = wasm_f32x4_add(wasm_f32x4_mul(p, x2), S(8.3333333e-3f));
  p = wasm_f32x4_add(wasm_f32x4_mul(p, x2), S(-1.6666667e-1f));
  p = wasm_f32x4_add(wasm_f32x4_mul(p, x2), S(1.0f));
  return wasm_f32x4_mul(p, x);
}
static inline float sinf_turns(float y) { return wasm_f32x4_extract_lane(sin_turns(S(y)), 0); }
static inline float sqrtf_(float x) { return wasm_f32x4_extract_lane(wasm_f32x4_sqrt(S(x)), 0); }

/* Counter-based hash: the same function in C, JS (Math.imul) and WGSL, so every version builds the
   same scene from the sprite index alone. */
static inline u32 hash2d(u32 x) {
  x ^= x >> 16; x *= 0x7feb352du;
  x ^= x >> 15; x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}
static inline float u01(u32 i, u32 k) { return (float)(hash2d(i * 0x9E3779B9u + k * 0x85EBCA6Bu) >> 8) * (1.0f / 16777216.0f); }

/* Build sprites [i0, i1): disk of radius 1, circular orbits, size / spin / phase from the index. */
EXPORT(init) void init(int i0, int i1) {
  for (int i = i0; i < i1; i++) {
    u32 u = (u32)i;
    float r = 0.06f + 0.94f * sqrtf_(u01(u, 1));
    float a = u01(u, 2);
    float c = sinf_turns(a + 0.25f), s = sinf_turns(a);
    float v = sqrtf_(G_GRAV / r) * (0.97f + 0.06f * u01(u, 3));
    px[i] = r * c; py[i] = r * s;
    vx[i] = -s * v; vy[i] = c * v;
    sz[i] = 0.0016f + 0.0026f * u01(u, 4);
    sp[i] = (u01(u, 5) - 0.5f) * 5.0f;
    ph[i] = u01(u, 6) * 6.2831853f;
  }
}

static inline float rand01(void) {
  u32 x = director_rng;
  x ^= x << 13; x ^= x >> 17; x ^= x << 5;
  director_rng = x;
  return (float)(x >> 8) * (1.0f / 16777216.0f);
}

static void sync_cmd_packets(void) {
  int n = 0;
  for (int i = 0; i < MAX_CMDS; i++) {
    if (anomalies[i].active > 0.5f) {
      float prog = anomalies[i].age / (anomalies[i].ttl > 1e-4f ? anomalies[i].ttl : 1.0f);
      float env = (1.0f - prog) * (1.0f - prog);
      float *o = cmd_frame.f + 16 + n * 8;
      o[0] = anomalies[i].x; o[1] = anomalies[i].y;
      o[2] = anomalies[i].radius * (0.55f + 0.75f * prog);
      o[3] = anomalies[i].strength * env;
      o[4] = anomalies[i].swirl * env; o[5] = prog; o[6] = 0.0f; o[7] = 0.0f;
      n++;
    }
  }
  for (int k = n; k < MAX_CMDS; k++) {
    wasm_v128_store(cmd_frame.f + 16 + k * 8, S(0.0f));
    wasm_v128_store(cmd_frame.f + 20 + k * 8, S(0.0f));
  }
  active_cmds = n;
}

EXPORT(clear_cmds) void clear_cmds(void) {
  for (int i = 0; i < MAX_CMDS; i++) anomalies[i].active = 0.0f;
  active_cmds = 0;
  director_next_t = 0.5f;
  director_rng = 0x9E3779B9u;
  sync_cmd_packets();
}

/* A gameplay event: a radial shockwave with a vortex around (x, y). */
EXPORT(spawn_pulse) void spawn_pulse(float x, float y, float strength, float radius, float swirl, float ttl) {
  int slot = 0;
  float best = 1e9f;
  for (int i = 0; i < MAX_CMDS; i++) {
    if (anomalies[i].active < 0.5f) { slot = i; break; }
    float rem = anomalies[i].ttl - anomalies[i].age;
    if (rem < best) { best = rem; slot = i; }
  }
  Anomaly *a = &anomalies[slot];
  a->x = x; a->y = y; a->radius = radius; a->strength = strength; a->swirl = swirl;
  a->age = 0.0f; a->ttl = ttl > 0.05f ? ttl : 1.5f; a->active = 1.0f;
  float r2 = x * x + y * y;
  if (r2 > 0.01f) { /* drift along the orbit */
    float inv = 1.0f / sqrtf_(r2), v = sqrtf_(G_GRAV / sqrtf_(r2));
    a->vx = -y * inv * v; a->vy = x * inv * v;
  } else { a->vx = a->vy = 0.0f; }
  sync_cmd_packets();
}

/* C/wasm "gameplay director": ages events, moves them along their orbits, optionally spawns new ones. */
EXPORT(tick_director) int tick_director(float t, float dt, int auto_spawn) {
  for (int i = 0; i < MAX_CMDS; i++) {
    Anomaly *a = &anomalies[i];
    if (a->active > 0.5f) {
      a->age += dt;
      if (a->age >= a->ttl) { a->active = 0.0f; continue; }
      float r2 = a->x * a->x + a->y * a->y + SOFT;
      float k = -G_GRAV / (r2 * sqrtf_(r2));
      a->vx += a->x * k * dt; a->vy += a->y * k * dt;
      a->x += a->vx * dt; a->y += a->vy * dt;
    }
  }
  if (auto_spawn) {
    if (t < director_next_t - 5.0f) director_next_t = t + 0.4f;
    if (t >= director_next_t && active_cmds < 4) {
      float ang = rand01(), rad = 0.25f + 0.6f * rand01();
      float sign = rand01() > 0.45f ? 1.0f : -0.85f;
      spawn_pulse(rad * sinf_turns(ang + 0.25f), rad * sinf_turns(ang), sign * (0.5f + 0.3f * rand01()),
                  0.12f + 0.06f * rand01(), (rand01() > 0.5f ? 1.0f : -1.0f) * 0.45f, 2.2f);
      director_next_t = t + 0.85f + 0.55f * rand01();
    }
  }
  sync_cmd_packets();
  return active_cmds;
}

EXPORT(build_cmd) void build_cmd(float t, float dt, int n, float cx, float cy, float kx, float ky, float W, float H, int cull) {
  cmd_frame.f[0] = t; cmd_frame.f[1] = dt; cmd_frame.f[2] = G_GRAV; cmd_frame.f[3] = SOFT;
  cmd_frame.f[4] = WAVE; cmd_frame.u[5] = (u32)n;
  cmd_frame.u[6] = (cull ? 1u : 0u) | ((u32)active_cmds << 8); cmd_frame.u[7] = 0;
  cmd_frame.f[8] = cx; cmd_frame.f[9] = cy; cmd_frame.f[10] = kx; cmd_frame.f[11] = ky;
  cmd_frame.f[12] = W; cmd_frame.f[13] = H; cmd_frame.f[14] = 0.0f; cmd_frame.f[15] = 0.0f;
}

/* Gameplay events on 4 sprites (noinline keeps the zero-event loop spill-free) */
static __attribute__((noinline)) void apply_cmds_simd(v128_t x, v128_t y, v128_t *ux, v128_t *uy, float dt, int ncmd) {
  for (int c = 0; c < ncmd; c++) {
    const float *cp = cmd_frame.f + 16 + c * 8;
    v128_t dx = wasm_f32x4_sub(x, S(cp[0])), dy = wasm_f32x4_sub(y, S(cp[1]));
    float rad = cp[2];
    v128_t r2 = wasm_f32x4_add(wasm_f32x4_add(wasm_f32x4_mul(dx, dx), wasm_f32x4_mul(dy, dy)), S(SOFT));
    v128_t q = wasm_f32x4_div(S(1.0f), wasm_f32x4_add(S(1.0f), wasm_f32x4_mul(r2, S(1.0f / (rad * rad + 1e-6f)))));
    v128_t inv_r = wasm_f32x4_div(wasm_f32x4_mul(q, q), wasm_f32x4_sqrt(r2));
    v128_t fr = wasm_f32x4_mul(inv_r, S(cp[3] * dt)), fs = wasm_f32x4_mul(inv_r, S(cp[4] * dt));
    *ux = wasm_f32x4_add(*ux, wasm_f32x4_sub(wasm_f32x4_mul(dx, fr), wasm_f32x4_mul(dy, fs)));
    *uy = wasm_f32x4_add(*uy, wasm_f32x4_add(wasm_f32x4_mul(dy, fr), wasm_f32x4_mul(dx, fs)));
  }
}

/* The shared step for 4 sprites: gravity -G p / |p|^3, events, then angle and pulsing scale.
   The pulse uses |p| after the move (unsoftened), the same radius every renderer uses. */
#define STEP4(i, t, dt, ncmd)                                                                             \
  v128_t x = wasm_v128_load(px + (i)), y = wasm_v128_load(py + (i));                                      \
  v128_t ux = wasm_v128_load(vx + (i)), uy = wasm_v128_load(vy + (i));                                    \
  v128_t r2 = wasm_f32x4_add(wasm_f32x4_add(wasm_f32x4_mul(x, x), wasm_f32x4_mul(y, y)), S(SOFT));        \
  v128_t r = wasm_f32x4_sqrt(r2);                                                                         \
  v128_t inv3 = wasm_f32x4_div(S(-G_GRAV * (dt)), wasm_f32x4_mul(r2, r));                                 \
  ux = wasm_f32x4_add(ux, wasm_f32x4_mul(x, inv3));                                                       \
  uy = wasm_f32x4_add(uy, wasm_f32x4_mul(y, inv3));                                                       \
  if (__builtin_expect((ncmd) != 0, 0)) apply_cmds_simd(x, y, &ux, &uy, (dt), (ncmd));                    \
  x = wasm_f32x4_add(x, wasm_f32x4_mul(ux, S(dt)));                                                       \
  y = wasm_f32x4_add(y, wasm_f32x4_mul(uy, S(dt)));                                                       \
  wasm_v128_store(px + (i), x); wasm_v128_store(py + (i), y);                                             \
  wasm_v128_store(vx + (i), ux); wasm_v128_store(vy + (i), uy);                                           \
  v128_t turns = wasm_f32x4_mul(wasm_f32x4_add(wasm_f32x4_mul(wasm_v128_load(sp + (i)), S(t)),            \
                                               wasm_v128_load(ph + (i))), S(INV2PI));                     \
  v128_t rp = wasm_f32x4_sqrt(wasm_f32x4_add(wasm_f32x4_mul(x, x), wasm_f32x4_mul(y, y))); /* |p| after the move */ \
  v128_t pulse = sin_turns(wasm_f32x4_mul(wasm_f32x4_sub(S(1.3f * (t)), wasm_f32x4_mul(rp, S(6.0f))), S(INV2PI))); \
  v128_t k = wasm_f32x4_mul(wasm_v128_load(sz + (i)), wasm_f32x4_add(S(1.0f), wasm_f32x4_mul(pulse, S(WAVE))))

/* 16 B records: x, y, angle (radians), scale (half-extent). */
EXPORT(step16) void step16(int i0, int i1, float t, float dt) {
  const float INV2PI = 0.159154943f;
  const int ncmd = active_cmds;
  for (int i = i0; i < i1; i += 4) {
    STEP4(i, t, dt, ncmd);
    v128_t ang = wasm_f32x4_mul(turns, S(6.28318530718f));
    v128_t a0 = wasm_i32x4_shuffle(x, y, 0, 4, 1, 5), a1 = wasm_i32x4_shuffle(x, y, 2, 6, 3, 7);
    v128_t b0 = wasm_i32x4_shuffle(ang, k, 0, 4, 1, 5), b1 = wasm_i32x4_shuffle(ang, k, 2, 6, 3, 7);
    float *o = out + i * 4;
    wasm_v128_store(o + 0, wasm_i32x4_shuffle(a0, b0, 0, 1, 4, 5));
    wasm_v128_store(o + 4, wasm_i32x4_shuffle(a0, b0, 2, 3, 6, 7));
    wasm_v128_store(o + 8, wasm_i32x4_shuffle(a1, b1, 0, 1, 4, 5));
    wasm_v128_store(o + 12, wasm_i32x4_shuffle(a1, b1, 2, 3, 6, 7));
  }
}

/* Two floats in [-1, 1] -> one u32 of snorm16 (lo | hi << 16), like WGSL pack2x16snorm. */
static inline v128_t pack2x16snorm_simd(v128_t lo, v128_t hi) {
  v128_t a = wasm_i32x4_trunc_sat_f32x4(wasm_f32x4_nearest(wasm_f32x4_mul(wasm_f32x4_pmin(wasm_f32x4_pmax(lo, S(-1.0f)), S(1.0f)), S(32767.0f))));
  v128_t b = wasm_i32x4_trunc_sat_f32x4(wasm_f32x4_nearest(wasm_f32x4_mul(wasm_f32x4_pmin(wasm_f32x4_pmax(hi, S(-1.0f)), S(1.0f)), S(32767.0f))));
  return wasm_v128_or(wasm_v128_and(a, SI(0xFFFF)), wasm_i32x4_shl(b, 16));
}
/* Two floats in [0, 1] -> one u32 of unorm16, like WGSL pack2x16unorm. */
static inline v128_t pack2x16unorm_simd(v128_t lo, v128_t hi) {
  v128_t a = wasm_u32x4_trunc_sat_f32x4(wasm_f32x4_nearest(wasm_f32x4_mul(wasm_f32x4_pmin(wasm_f32x4_pmax(lo, S(0.0f)), S(1.0f)), S(65535.0f))));
  v128_t b = wasm_u32x4_trunc_sat_f32x4(wasm_f32x4_nearest(wasm_f32x4_mul(wasm_f32x4_pmin(wasm_f32x4_pmax(hi, S(0.0f)), S(1.0f)), S(65535.0f))));
  return wasm_v128_or(a, wasm_i32x4_shl(b, 16));
}

/* 8 B records: snorm16 x/2, y/2 (positions within +-2) and unorm16 angle (turns), scale / SMAX. */
EXPORT(step8) void step8(int i0, int i1, float t, float dt) {
  const float INV2PI = 0.159154943f;
  const int ncmd = active_cmds;
  u32 *o32 = (u32 *)out;
  for (int i = i0; i < i1; i += 4) {
    STEP4(i, t, dt, ncmd);
    v128_t fr = wasm_f32x4_sub(turns, wasm_f32x4_floor(turns));
    v128_t u0 = pack2x16snorm_simd(wasm_f32x4_mul(x, S(0.5f)), wasm_f32x4_mul(y, S(0.5f)));
    v128_t u1 = pack2x16unorm_simd(fr, wasm_f32x4_mul(k, S(1.0f / SMAX)));
    wasm_v128_store(o32 + i * 2, wasm_i32x4_shuffle(u0, u1, 0, 4, 1, 5));
    wasm_v128_store(o32 + i * 2 + 4, wasm_i32x4_shuffle(u0, u1, 2, 6, 3, 7));
  }
}
