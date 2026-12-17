// Fits the game's grip-driving sliders to a realistic reference car.
//
// The reference is a standard nonlinear single-track model with:
//   - Pacejka Magic Formula tyres (normalised cornering stiffness ~17/rad front, ~19.5/rad rear,
//     peak near 6-7 degrees, about 85-90% of peak left at 20 degrees)
//   - tyre load sensitivity
//   - lateral load transfer per axle (left/right wheel loads), front roll-stiffness share 55%
//   - longitudinal load transfer
//   - a friction ellipse for combined slip
//   - yaw inertia index 1 (Iz = m*a*b)
//   - traction control, as on a modern car: the engine's force is capped at the rear tyres' grip left over
//     from cornering (the game has the same rule)
// It runs in the game's own units: the same wheelbase, mass 1 and peak grip = T_GRIP. So it matches the
// *shape* of the handling (balance, understeer, limit behaviour, yaw response), not the game's absolute
// grip or speed.
//
// Both models get the same open-loop front-wheel angle at a held speed. Steering-key mapping and drift
// features are game design and aren't fitted.
//
// Build and run: make fit (see the Makefile). Prints the cost before and after, and the fitted values.
#include <eadk.h>
#include <math.h>
#include <stdint.h>
void eadk_display_push_rect(eadk_rect_t r, const eadk_color_t* px) {}
void eadk_display_push_rect_uniform(eadk_rect_t r, eadk_color_t c) {}
void eadk_display_draw_string(const char* t, eadk_point_t p, bool l, eadk_color_t f, eadk_color_t b) {}
uint32_t _eadk_timing_millis_low(void) { return 0; }
uint32_t _eadk_timing_millis_high(void) { return 0; }
void _eadk_keyboard_scan_do_scan(void) {}
uint32_t _eadk_keyboard_scan_low(void) { return 0; }
uint32_t _eadk_keyboard_scan_high(void) { return 0; }
void eadk_timing_msleep(uint32_t ms) {}

#define main apex_main
#include "../../src/main.c"
#undef main

// ---------------- reference car ----------------
typedef struct { float B, C, E; } MF;
static const MF REF_F = {11.0f, 1.55f, -0.6f}, REF_R = {11.0f, 1.55f, -0.6f};
// front-engined: CG 1.1 behind the front axle and 1.3 ahead of the rear (54% of the weight on the front)
static const float RA = 1.1f, RB = 1.3f;
static const float H_CG = 0.48f, TRACK_W = 1.43f, FRONT_ROLL = 0.6f, FIT_LOAD_SENS = 0.12f;
static const float IZ = 1.1f * 1.3f;  // inertia index 1: Iz = m a b

static float mf(MF t, float alpha) {  // normalised: peak about 1 at Fz = Fz0
  float x = t.B * alpha;
  return sinf(t.C * atanf(x - t.E * (x - atanf(x))));
}
static float mf_peak(MF t) {
  float best = 0;
  for (float a = 0; a < 0.6f; a += 0.0005f) best = fmaxf(best, mf(t, a));
  return best;
}

typedef struct { float vf, vl, w, ay, ax, tc_room; } Ref;
// One axle: two wheels at the same slip angle, loads split by lateral load transfer
static float axle_force(MF t, float pk, float alpha, float fz_axle, float dfz, float fx_use) {
  float total = 0;
  for (int s = -1; s <= 1; s += 2) {
    float fz = fmaxf(0, fz_axle / 2 + s * dfz), fz0 = TUNE(T_GRIP) / 4;
    float mu = 1 - FIT_LOAD_SENS * (fz / fz0 - 1);
    float d = mu * fz / pk;  // so the axle's peak at nominal load is fz
    float fx = fx_use * fz / fmaxf(fz_axle, 1e-3f), lat_room  // a limited-slip diff: drive split by load
      = sqrtf(fmaxf(0.04f, 1 - fminf(1, (fx * fx) / (d * d * pk * pk + 1e-6f))));
    total += -d * mf(t, alpha) * lat_room;
  }
  return total;
}
static void ref_step(Ref* c, float delta, float ax_cmd, float h) {
  static float pkf = 0, pkr = 0;
  if (!pkf) pkf = mf_peak(REF_F), pkr = mf_peak(REF_R);
  float g = TUNE(T_GRIP), vmag = fmaxf(fabsf(c->vf), V_MIN);
  float fzf = g * RB / (RA + RB) - c->ax * H_CG / (RA + RB), fzr = g - fzf;  // per unit mass, total = grip
  float dfz = c->ay * H_CG / TRACK_W;                                  // total lateral transfer
  float cd = cosf(delta), sd = sinf(delta), fl = c->vl + c->w * RA;
  float par = c->vf * cd + fl * sd, perp = fl * cd - c->vf * sd;
  float a_f = atan2f(perp, fmaxf(fabsf(par), V_MIN)), a_r = atan2f(c->vl - c->w * RB, vmag);
  float Ff = axle_force(REF_F, pkf, a_f, fzf, FRONT_ROLL * dfz, 0);
  if (c->vf > V_MIN) ax_cmd = fminf(ax_cmd, c->tc_room);  // traction control: only the rear tyres' spare grip
  float Fr = axle_force(REF_R, pkr, a_r, fzr, (1 - FRONT_ROLL) * dfz, fabsf(ax_cmd));
  float nvf = c->vf + (ax_cmd - Ff * sd + c->w * c->vl) * h;
  c->vl += (Ff * cd + Fr - c->w * c->vf) * h;
  c->vf = nvf;
  c->w += (RA * Ff * cd - RB * Fr) / IZ * h;
  c->tc_room = sqrtf(fmaxf(0, fzr * fzr - Fr * Fr));
  c->ay = Ff * cd + Fr;
  c->ax += (ax_cmd - Ff * sd - c->ax) * fminf(1, h / 0.1f);
}

// ---------------- the game's physics, open loop ----------------
static void game_reset(float v) { memset(&car, 0, sizeof car); car.vz = v; car.speed = v; }
static void game_body(float* vf, float* vl) {
  *vf = car.vx * sinf(car.heading) + car.vz * cosf(car.heading);
  *vl = car.vx * cosf(car.heading) - car.vz * sinf(car.heading);
}
static void game_hold_speed(float v) {  // keep the forward speed fixed (a cruise control on both models)
  float vf, vl;
  game_body(&vf, &vl);
  vf = v;
  car.vx = sinf(car.heading) * vf + cosf(car.heading) * vl;
  car.vz = cosf(car.heading) * vf - sinf(car.heading) * vl;
}

// ---------------- manoeuvres ----------------
// Each one gives a steering angle over time at a held speed; both models' yaw rate and body slip are
// compared every 1/60 s, relative to the size of the reference's own response.
typedef float (*Steer)(float t, float v);
static float ramp(float t, float v) { return fminf(0.3f, 0.05f * t); }  // slow ramp to well past the limit
static float step_small(float t, float v) { return t > 0.2f ? 0.6f / v : 0; }        // linear-range step
static float step_big(float t, float v) { return t > 0.2f ? 0.22f : 0; }             // a sudden full turn-in
static float sine(float t, float v) { return 0.9f / v * sinf(6.2832f * 0.8f * t); }   // weaving
static float release(float t, float v) { return t < 1.5f ? 0.2f : 0; }               // let go mid-corner
typedef struct { Steer f; float v, T; const char* name; int throttle; } Test;  // throttle: full engine, speed free
static const Test TESTS[] = {
    {ramp, 20, 5, "power ramp 20", 1}, {step_big, 40, 2.5f, "power turn 40", 1}, {release, 25, 3, "power release 25", 1},
    {ramp, 15, 6, "ramp 15"},          {ramp, 30, 6, "ramp 30"},        {ramp, 45, 6, "ramp 45"},
    {ramp, 60, 6, "ramp 60"},          {step_small, 25, 2, "step 25"},  {step_small, 50, 2, "step 50"},
    {step_big, 35, 2, "big step 35"},  {sine, 40, 3, "sine 40"},        {release, 35, 3, "release 35"},
};
#define N_TESTS (int)(sizeof TESTS / sizeof TESTS[0])

static float run_test(const Test* t, int verbose) {
  Ref r = {t->v, 0, 0, 0, 0, 1e9f};
  game_reset(t->v);
  float err_w = 0, err_b = 0, ref_w = 1e-3f, ref_b = 1e-3f;
  int n = (int)(t->T * 120);
  for (int i = 0; i < n; i++) {
    float time = i * PHYS_DT, d = t->f(time, t->v);
    float top = TUNE(T_TOP), drive_ref = t->throttle ? TUNE(T_ENGINE) * fmaxf(0, 1 - (r.vf / top) * (r.vf / top)) : 0;
    ref_step(&r, d, drive_ref, PHYS_DT);
    force_delta = d;
    physics(t->throttle ? K_UP : 0, PHYS_DT);
    if (!t->throttle) r.vf = t->v, game_hold_speed(t->v);
    if (i % 2) continue;
    float vf, vl;
    game_body(&vf, &vl);
    float bg = atan2f(vl, vf), br = atan2f(r.vl, r.vf);
    err_w += (car.yaw_rate - r.w) * (car.yaw_rate - r.w), ref_w += r.w * r.w;
    err_b += (bg - br) * (bg - br), ref_b += br * br;
    if (verbose > 1 && i % 60 == 0)
      printf("  %-12s t=%.1f  yaw ref %6.3f game %6.3f   slip ref %6.3f game %6.3f\n", t->name, time, r.w, car.yaw_rate, br, bg);
  }
  float c = sqrtf(err_w / ref_w) + 0.5f * sqrtf(err_b / fmaxf(ref_b, 0.02f * n / 2));
  if (verbose) printf("  %-12s cost %.3f  (yaw %.3f, slip %.3f)\n", t->name, c, sqrtf(err_w / ref_w), sqrtf(err_b / fmaxf(ref_b, 0.02f * n / 2)));
  return c;
}
static float cost(int verbose) {
  float c = 0;
  for (int k = 0; k < N_TESTS; k++) c += run_test(&TESTS[k], verbose);
  return c / N_TESTS;
}

int main(int argc, char** argv) {
  force_delta = 0;
  for (int i = 0; i < T_COUNT; i++) {
    char k[16];
    sprintf(k, "RACER_T%d", i);
    if (getenv(k)) apex_tune[i].v = atof(getenv(k));
  }
  int verbose = getenv("FIT_VERBOSE") ? atoi(getenv("FIT_VERBOSE")) : 1;
  {  // the reference tyre, for the record
    float pk = mf_peak(REF_F), apk = 0;
    for (float a = 0; a < 0.6f; a += 0.0005f) if (mf(REF_F, a) >= pk - 1e-5f) { apk = a; break; }
    printf("reference front tyre: peak at %.1f deg, %.0f%% of peak left at 20 deg, %.0f%% at 45 deg, cornering stiffness %.1f/rad\n",
           apk * 57.3f, 100 * mf(REF_F, 0.349f) / pk, 100 * mf(REF_F, 0.785f) / pk, (mf(REF_F, 0.001f) / 0.001f) / pk);
  }
  printf("before: cost %.4f\n", cost(verbose));
  if (getenv("FIT_ONLY_REPORT")) return 0;
  // Fishtail damping isn't fitted: the fit wants 0, but on keys a full-lock slalom then snaps round. At 4 (it stands
  // in for a driver's small corrections) it costs the fit almost nothing.
  const int params[] = {T_FRONT, T_REAR, T_STIFF, T_SLIDE, T_INERTIA, T_COMBINED};
  const int np = sizeof params / sizeof params[0];
  float best = cost(0);
  for (float frac = 1.0f / 8; frac > 1.0f / 600;) {  // coordinate descent; the step halves when a pass finds nothing
    bool improved = false;
    for (int p = 0; p < np; p++) {
      Tune* t = &apex_tune[params[p]];
      for (int dir = -1; dir <= 1; dir += 2) {
        float old = t->v;
        t->v = fmaxf(t->lo, fminf(t->hi, old + dir * frac * (t->hi - t->lo)));
        float c = cost(0);
        if (c < best - 1e-5f) best = c, improved = true;
        else t->v = old;
      }
    }
    if (!improved) frac /= 2;
  }
  printf("after: cost %.4f\n", cost(verbose));
  for (int p = 0; p < np; p++) printf("FIT %d %s = %.3f\n", params[p], apex_tune[params[p]].name, apex_tune[params[p]].v);
  return 0;
}
