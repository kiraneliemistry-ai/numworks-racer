// Apex: a small low-poly time-trial racer for the NumWorks calculator (external app).
// Renders in horizontal strips: external apps get ~150 KB of RAM, less than one 320x240 frame.
#include <eadk.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if PLATFORM_DEVICE
#define IN_SECTION(s) __attribute__((section(s)))
#else
#define IN_SECTION(s)
#endif
const char eadk_app_name[] IN_SECTION(".rodata.eadk_app_name") = "Apex";
const uint32_t eadk_api_level IN_SECTION(".rodata.eadk_api_level") = 0;

#ifndef VIEW_SCALE  // the Mac build renders the 3D view at the display's resolution: VIEW_SCALE of its pixels per calculator pixel
#define VIEW_SCALE 1
#define W 320  // the 3D view, in its own pixels
#define H 240
#define W_MAX W
#define H_MAX H
#else
extern int apex_w, apex_h;  // set by the Mac host before the game starts
extern float apex_scale;
#endif
#define UI_W ((int)(W / VIEW_SCALE))  // the HUD and menus keep calculator-pixel coordinates
#define HUD_H 20
#define HUD_PX ((int)(HUD_H * VIEW_SCALE))
#define STRIP_H 44  // (H - HUD_H) / STRIP_H strips: each one reads every polygon, and reads of RAM are slow on the calculator
#define VIEW_CY (HUD_PX + (H - HUD_PX) / 2)
#define FOCAL (228.0f * VIEW_SCALE)  // ~70 degree horizontal field of view on the calculator
#define NEAR_Z 0.3f
// Draw distance, fixed; fog starts about halfway out. MAX_POLYS is sized for the busiest view at this distance.
#define FAR_Z 450.0f  // peaks near 1,650 polygons (Flow, looking at its corkscrew); measured 60+ fps at 300 (1,150), so ~50 fps here
#define FOG_START 234.0f

typedef struct { float x, y, z; } v3;
typedef uint16_t color;

static color rgb(int r, int g, int b) {
  return (color)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}
static color mix(color a, color b, float t) {  // t=0 -> a, t=1 -> b
  if (t <= 0) return a;
  if (t >= 1) return b;
  int ar = a >> 11, ag = (a >> 5) & 63, ab = a & 31;
  int br = b >> 11, bg = (b >> 5) & 63, bb = b & 31;
  return (color)(((int)(ar + (br - ar) * t) << 11) | ((int)(ag + (bg - ag) * t) << 5) |
                 (int)(ab + (bb - ab) * t));
}
static color shade(color c, float k) { return mix(0, c, k); }

static v3 vsub(v3 a, v3 b) { return (v3){a.x - b.x, a.y - b.y, a.z - b.z}; }
static float vdot(v3 a, v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static v3 vcross(v3 a, v3 b) {
  return (v3){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
static v3 vnorm(v3 a) {
  float l = sqrtf(vdot(a, a));
  return l > 0 ? (v3){a.x / l, a.y / l, a.z / l} : a;
}

// Wheels: track half-width, axle positions, radii and widths (rears larger, as on a formula car)
#define WX 1.1f
#define WF 2.0f
#define WR -1.7f
#define WR_F 0.54f
#define WR_R 0.54f
#define WW_F 0.53f
#define WW_R 0.53f

// ---- Palette (no purple) ----
static color C_SKY_TOP, C_FOG, C_GRASS, C_ROAD_A, C_ROAD_B, C_KICK_A, C_KICK_B, C_DECK_A, C_DECK_B, C_LAND_A, C_LAND_B, C_UNDER, C_WALL_A, C_WALL_B, C_CAR, C_CABIN, C_TRIM,
    C_TYRE, C_HUB, C_HUD_BG, C_HUD_TX, C_HUD_ACC, C_LINE_B, C_LINE_W, C_SKID, C_START, C_GATE, C_GATE_DONE, C_FINISH, C_GHOST, C_GHOST_DARK, C_AHEAD, C_LIGHT_STOP, C_LIGHT_GO, C_LIGHT_OFF, C_FLAP;

// ---- Track: built from pieces, like a track editor: straights and arcs, each easing the road to its own
// half width. Point to point: start line, three checkpoints, finish arch, then a short run-off to a wall.
// Layout checked by tools/track_check.py (reads these pieces): no overlaps, no folded inner edges.
#define MAX_PTS 600
#define WALL_H 1.0f
#define WALL_T 0.5f
#define CAR_HALF_W 1.37f  // half width over the tyres
#define CAR_HALF_L 3.0f   // half length, wing to wing
#define ARCH_H 5.0f
#define DECK 1.2f  // a bridge's depth below its road
#define BRIDGE_CLEAR 8.0f  // a road at least this far above another passes over it (the camera is 3.4 up)
#define GRAVITY 25.0f    // pulls the car along slopes
#define KERB_H 0.35f      // raised kerbs on the inside of bends: this tall, this wide, and a little grip lost riding them
#define KERB_W 3.36f
#define KERB_GRIP 0.85f
// Suspension: the body rides on springs (heave, pitch and roll each a damped spring), the wheels on the road
#define HEAVE_W 11.0f     // bounce, rad/s (about 1.75 Hz)
#define PITCH_W 14.0f
#define ROLL_W 12.0f
#define SUSP_Z 0.75f      // damping, of critical: settles with a trace of overshoot
#define LOAD_MIN 0.3f     // the lightest a crest makes the car: past that it leaves the ground (a sharp lip)
#define LOAD_SENS 0.8f    // grip grows as load^this: tyres grip a little less than in proportion to their load
#define ROLL_GAIN 0.1f    // body lean at full cornering grip, rad (more than life, to be seen)
#define ROLL_PROG 1.5f    // progressive springs: roll stiffness grows by this much more at the bump stops
#define PITCH_VIS 0.7f    // body pitch per share of load moved between the axles, rad (more than life)
#define KERB_FOLLOW 24.0f // the body follows the wheels over kerbs this briskly, rad/s: stiff, so it rattles too
#define KERB_Z 0.8f       // and damped, so it settles rather than rocking
#define KERB_BUMP 0.08f   // the kerb's bumps, of its height
#define KERB_PITCH 1.5f   // the body's pitch over the bumps, against the wheels' own (more than life, to be seen)
#define PITCH_K2 1.8f     // the body's pitch inertia over its mass (radius of gyration squared), units^2
#define REST (GRAVITY / (HEAVE_W * HEAVE_W))  // the springs' compression at rest
#define BUMP 0.32f        // the springs' travel past rest, to the bump stops (the ground model never asks more: load 2.5)
// The wings sit well behind the centre of mass, so the air turns the car to point along its path, as a weathervane:
// in pitch and in yaw, rad/s^2 per rad (of the angle off its path) per speed^2; and damps its turning, per speed
#define AERO_TURN 0.0045f
#define AERO_DAMP 0.04f
#define AIR_LOAD 0.5f
// In the air, speeding the wheels up turns the body the other way, nose up, and braking them tips it nose down (as a
// motocross rider's throttle and rear brake). Only while their speed changes: the throttle spins them up towards the
// engine's limit, the brake down to a stop, each quickly at first and then less and less, so the turn fades to nothing.
// WHEEL_K: the body's pitch rate per unit change of the wheels' surface speed; the time constants in s.
#define WHEEL_K 0.02f
#define WHEEL_MAX 130.0f
#define SPIN_UP_T 0.35f
#define SPIN_DOWN_T 0.25f     // the road asking less than this of the car's weight hands it to the rigid body (air_body)
#define DROOP 0.06f       // the most the body is drawn rising off its springs
// Jump travel: off the ground the springs let the wheels down DROOP_AIR of their usual extension further (eased in
// over DROOP_T s), so a landing meets the road sooner and is slowed over a longer stroke; with the wheels down it
// eases away over DROOP_OUT s, and only then is the car back on the ground model (which hasn't it)
#define DROOP_AIR 0.5f
#define DROOP_T 0.15f
#define DROOP_OUT 0.3f
// DRS, as in a qualifying lap: the rear wing's flap opens in a zone and shuts on the brake or a lift. Here it works
// by itself: open along a straight (on or off the throttle, shut on the brakes) (a zone ends DRS_RUN before the next bend, so it shuts before the
// braking zone) and on jumps, where it stays open through the air.
// Open, the wing makes DRS_DF less downforce and the drag at speed is DRS_DRAG less.
#define DRS_RUN 8         // points of straight ahead (3 units each) that make a zone
#define DRS_DF 0.25f
#define DRS_DRAG 0.15f
// The rear wing, a "Macarena" (Ferrari's, 2026): a main plane and two flaps, each leading onto the one behind it
// over a narrow slot. For DRS the top flap turns on an axle along its leading edge, up and over, to lie upside down
// with its trailing edge forward: the drag goes. Its axle is high up the flap, so the leading edge flicks out behind.
#define FLAP_SHUT 0.85f   // the top flap's angle up from pointing straight back (rad): shut...
#define FLAP_OPEN 3.05f   // ...and turned over, open
#define FLAP_CHORD 0.26f
#define FLAP_PIVOT 0.8f   // where its axle is, along it from the leading edge
#define SINK 0.16f        // and sinking onto them (a hard landing): its floor stays clear of the road
#define HEAVE_VIS 1.5f    // body drop per unit of spring compression (drawn a little larger than life)
#define SUSP_PIVOT 0.3f   // height the body pitches and rolls about
enum { G_NONE, G_CP, G_FINISH };
// deg 0: a straight `size` long; else an arc of radius `size`, + turns left. gate: at its start. rise: height
// gained over the piece, smoothed (SMOOTH).
// jump, the parts of a table top: 1 the takeoff's transition (a steady curve up from level), 3 its lip (straight on
// at the angle the curve reached), 4 the deck (the table), 5 the knuckle (curving over from the deck), 6 the landing
// (straight down), 2 its run-out (easing back to level). Drawn in their own colours: takeoff, deck, landing.
typedef struct { float size, deg, hw; uint8_t gate; float rise, wide; uint8_t jump; } Piece;
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"  // the pieces leave wide out: 0  // wide: the inside wall moved out this far, the room kerbed
#define SMOOTH 7
// Easy to get round, hard to be quick: the road is wide everywhere (15+ half width, a car is 2.4 across)
// and the slow corners are open, so a lap is never in doubt; the time is in the lines through the fast
// sweepers, carrying speed over the crests and how much the downhill right and the esses can be taken flat.
static const Piece PIECES[] = {
    {110, 0, 15, 0, 0},           // start straight
    {170, 50, 15, 0, 6},          // fast left sweeper, climbing
    {60, 0, 15, 0, 6},            // over a crest
    {140, -65, 16, 0, -12},       // fast right, downhill: flat out if the line's right
    {60, 0, 16, 0, 0},
    {42, 150, 19, 0, 0},          // hairpin left: wide, room to drift or to cut late
    {60, 0, 15, G_CP, 6},         // CP1, climbing
    {110, -40, 15, 0, 2},         // fast esses
    {110, 40, 15, 0, 0},
    {80, 0, 15, 0, 0},
    {52, -180, 18, 0, 0},         // long right-hander: a wide line or a tight one
    {70, 0, 15, G_CP, -4},        // CP2
    {220, 25, 15, 0, -4},         // flat-out kink
    {70, 0, 15, 0, 7},            // up a hill
    {85, -90, 16, 0, -7},         // right over the top and down
    {50, 0, 15, G_CP, 0},         // CP3
    {60, -35, 16, 0, 0},          // flick left-right, straight-lined at speed
    {60, 35, 16, 0, 0},
    {120, 0, 15, 0, 0},           // finish straight
    {45, 0, 15, G_FINISH, 0},     // run-off past the arch
};
// Ridge: a hill climb. Narrower road, big height changes, blind crests and a curving drop into a hairpin.
static const Piece RIDGE[] = {
    {60, 0, 13, 0, 0},            // start
    {120, 35, 13, 0, 8},          // climbing left
    {70, -40, 13, 0, 8},          // climbing right
    {45, -60, 14, 0, 2},          // right at the top
    {50, 40, 12, G_CP, -1},       // CP1, over the crest and left
    {90, 30, 12, 0, 0},           // along the ridge: left
    {90, -35, 12, 0, 0},          // and right
    {200, -30, 13, 0, -17},       // the drop, curving right
    {32, 170, 17, 0, 0},          // hairpin left at the bottom
    {150, -25, 13, 0, 10},        // climb back up
    {60, -60, 13, G_CP, 3},       // CP2, right over a crest
    {60, 20, 13, 0, -3},
    {36, -150, 16, 0, 0},         // tight right hairpin
    {90, 30, 13, 0, -3},
    {140, 45, 13, 0, 8},          // long uphill left
    {40, -20, 12, G_CP, 0},       // CP3
    {70, -80, 13, 0, -10},        // downhill right
    {60, 70, 13, 0, -2},          // left
    {60, 0, 13, 0, 0},            // finish
    {45, 0, 13, G_FINISH, 0},     // run-off past the arch
};
// Flow: wide and always turning. Chained sweepers, a slalom and big drift corners; small dips and rises.
static const Piece FLOW[] = {
    {60, 0, 16, 0, 0},            // start
    {70, -90, 16, 0, 0},          // square right
    {70, 0, 15, 0, 6},            // up a short rise...
    {40, 0, 15, 0, -6},           // ...over the crest and down
    {34, 150, 21, 0, 0, 6},       // wide drift hairpin left at the bottom, a wide kerb on its inside
    {60, -30, 13, G_CP, 0},       // CP1, the road narrows
    {30, -100, 15, 0, 0},         // tight right...
    {30, 100, 15, 0, 0},          // ...flicked left
    {100, -20, 16, 0, 4},         // gentle uphill right
    {50, 160, 19, 0, -4},         // downhill hairpin left
    {40, -70, 14, G_CP, 0},       // CP2: a tighter right out of the hairpin
    {32, 95, 13, 0, 0},           // slalom: tight and narrow, no straight line through it
    {32, -100, 13, 0, 0},
    {32, 85, 13, 0, 0},
    {38, -225, 19, 0, 0},         // the carousel: a held drift on full power beats gripping round it
    {32, -120, 17, 0, 13},        // then a corkscrew: another full turn, tighter, climbing over the carousel...
    {32, -240, 17, 0, 15},
    {60, 70, 16, 0, -14},         // ...and a ramp back down, left
    {70, -60, 16, 0, -14},        // and right
    {40, 0, 15, G_CP, 0},         // CP3
    {110, 45, 16, 0, 0},          // sweeping left
    {90, -60, 16, 0, 0},          // and right
    {60, 0, 16, 0, 0},            // finish
    {45, 0, 16, G_FINISH, 0},     // run-off past the arch
};
// Jumps: a test track for flight. Sharp-lipped kickers (the track isn't smoothed), each cleared by two car
// lengths and more at speed, between easy bends.
// Table tops, built as dirt jumps are: a smooth transition longer than the car up to a straight lip; a flat deck at
// the lip's height, so a short jump rolls across it rather than into a gap; a rounded knuckle; and a landing at the
// takeoff's angle but steeper, as built (a thrown thing comes down at the angle it left, so a landing at that angle
// runs alongside a fast car's path and it floats far down it), from where a car at about 50
// clears the deck to past where one at 65-70 comes down, easing out level; slower ones land on the deck. s, the lip's slope, is 2 x the transition's rise over its length.
static const Piece JUMPS[] = {
    {70, 0, 22, 0, 0},                // start, widening
    {24, 0, 26, 0, 2.4f, 0, 1},       // a small table top, s 0.2: transition...
    {6, 0, 26, 0, 1.2f, 0, 3},        // lip (a car length)
    {22, 0, 30, 0, 0, 0, 4},          // deck
    {20, 0, 32, 0, -3, 0, 5},         // knuckle, rounded
    {100, 0, 32, 0, -30, 0, 6},       // landing, 0.3: wide, so there's no need of walls in the air
    {40, 0, 30, 0, -6, 0, 2},         // run-out
    {60, 70, 16, 0, 0},               // left
    {60, 0, 22, G_CP, 0},             // CP1: straight at the jump
    {28, 0, 26, 0, 4.2f, 0, 1},       // a bigger one, s 0.3
    {6, 0, 26, 0, 1.8f, 0, 3},
    {55, 0, 30, 0, 0, 0, 4},
    {20, 0, 32, 0, -4.5f, 0, 5},
    {125, 0, 32, 0, -56, 0, 6},       // 0.45
    {50, 0, 30, 0, -11.25f, 0, 2},
    {60, -90, 16, 0, 0},              // right
    {70, 0, 22, G_CP, 0},             // CP2
    {32, 0, 26, 0, 5.6f, 0, 1},       // the big one, s 0.35
    {6, 0, 26, 0, 2.1f, 0, 3},
    {67, 0, 30, 0, 0, 0, 4},
    {20, 0, 32, 0, -5, 0, 5},
    {140, 0, 34, 0, -70, 0, 6},       // 0.5
    {60, 0, 30, 0, -15, 0, 2},
    {50, 80, 16, 0, 0},               // left at the bottom
    {60, 0, 22, G_CP, 0},             // CP3
    {28, 0, 26, 0, 4.2f, 0, 1},       // a last one, s 0.3
    {6, 0, 26, 0, 1.8f, 0, 3},
    {51, 0, 30, 0, 0, 0, 4},
    {20, 0, 32, 0, -4.5f, 0, 5},
    {125, 0, 32, 0, -56, 0, 6},
    {50, 0, 30, 0, -11.25f, 0, 2},
    {40, 0, 20, 0, 0},
    {45, 0, 16, G_FINISH, 0},         // run-off past the arch
};
// kerb: share of each bend kerbed; kerb_deg: only bends turning at least this far get one
// sharp: heights left unsmoothed, so a ramp's lip is a lip
typedef struct { const char* name; const Piece* p; int n; float kerb, kerb_deg; bool sharp; } Track;
#define TRACK(name, a, kerb, kerb_deg, ...) {name, a, (int)(sizeof a / sizeof a[0]), kerb, kerb_deg, __VA_ARGS__}
static const Track TRACKS[] = {TRACK("Valley", PIECES, 1, 0), TRACK("Ridge", RIDGE, 0.6f, 40), TRACK("Flow", FLOW, 1, 0),
                               TRACK("Jumps", JUMPS, 1, 0, true)};
#define N_TRACKS (int)(sizeof TRACKS / sizeof TRACKS[0])
static int track;  // the one being driven
#define N_CPS 3
static int n_pts, gate_idx[N_CPS + 1];  // checkpoints, then the finish
static float px[MAX_PTS], pz[MAX_PTS], nx[MAX_PTS], nz[MAX_PTS], hw[MAX_PTS];  // n = unit normal to the left
static float ry[MAX_PTS];  // road height
static bool bridge[MAX_PTS];  // this point's road passes over another stretch: a deck, not a bank down to the ground
static float kerb_x[MAX_PTS];
static bool drs_zone[MAX_PTS];  // DRS may open here: a straight (60 units on, near enough level in heading) or a jump
static uint8_t jump_t[MAX_PTS];  // the stretch ending at each point is a kicker (1) or a landing (2)  // the kerb's extra width there (a piece's wide)
static uint8_t kerb_t[MAX_PTS];  // raised kerb on the stretch ending at each point: 1 left, 2 right; 4, 8: the
                                 // rest of that kerbed bend's inside, edged in plain white so the kerb stands alone; 16: a bend
                                 // too gentle for a kerb, edged in white like a straight

static void smooth(float* a) {  // moving average over +-SMOOTH points, twice: slopes ease in and out
  static float t[MAX_PTS];
  for (int pass = 0; pass < 2; pass++) {
    for (int i = 0; i < n_pts; i++) {
      float sum = 0;
      for (int k = -SMOOTH; k <= SMOOTH; k++) sum += a[i + k < 0 ? 0 : i + k >= n_pts ? n_pts - 1 : i + k];
      t[i] = sum / (2 * SMOOTH + 1);
    }
    memcpy(a, t, n_pts * sizeof *a);
  }
}

// The road's slope along itself at point i (height per unit), from its neighbours
// A damped spring: x eases to want at w rad/s with damping z (of critical), over h seconds. Semi-implicit: the
// position steps with the new rate, which keeps it stable.
static void spring(float* x, float* v, float want, float w, float z, float h) {
  *v += (w * w * (want - *x) - 2 * z * w * *v) * h;
  *x += *v * h;
}

static float road_slope(int i) {
  int a = i > 0 ? i - 1 : 0, b = i + 1 < n_pts ? i + 1 : n_pts - 1;
  return (ry[b] - ry[a]) / hypotf(px[b] - px[a], pz[b] - pz[a]);
}

// A point beside the road: `off` to the left of centre point i (negative: right), `up` above the surface
static v3 road_pt(int i, float off, float up) { return (v3){px[i] + nx[i] * off, ry[i] + up, pz[i] + nz[i] * off}; }

// Piece q of t is a kerbed bend turning the same way as piece p: their kerbs run on into each other
static bool kerbed_join(const Track* t, int p, int q) {
  if (q < 0 || q >= t->n) return false;
  const Piece *a = &t->p[p], *b = &t->p[q];
  return a->deg * b->deg > 0 && b->size < 150 && fabsf(b->deg) >= t->kerb_deg;
}

static float wrap_angle(float a);
static void build_track(void) {
  const Track* t = &TRACKS[track];
  float x = 0, z = 0, h = 0, w = t->p[0].hw;
  int g = 0;
  n_pts = 0;
  px[0] = x, pz[0] = z, hw[0] = w, ry[0] = 0, n_pts = 1;
  for (int p = 0; p < t->n; p++) {
    const Piece* pc = &t->p[p];
    if (pc->gate) gate_idx[g++] = n_pts - 1;
    float ang = pc->deg * 0.017453293f, len = pc->deg ? fabsf(ang) * pc->size : pc->size, w0 = w, y0 = ry[n_pts - 1];
    int steps = (int)(len / 3.0f + 0.5f);
    if (steps < 1) steps = 1;
    for (int k = 1; k <= steps && n_pts < MAX_PTS; k++) {
      float hm = h - ang / steps / 2;  // mid-step heading: arcs stay arcs
      h -= ang / steps;
      x += sinf(hm) * len / steps;
      z += cosf(hm) * len / steps;
      w = w0 + (pc->hw - w0) * k / steps;
      px[n_pts] = x, pz[n_pts] = z, hw[n_pts] = w;
      // wide: the centre moves in by half and the road widens by half, so only the inside edge moves; eased in
      // and out. After x, z: the pieces after it are where they were.
      float e = pc->wide * fminf(1, 2.5f * sinf(3.1415927f * (k - 0.5f) / steps)), sg = pc->deg > 0 ? 1 : -1;
      px[n_pts] -= cosf(hm) * e / 2 * sg, pz[n_pts] += sinf(hm) * e / 2 * sg, hw[n_pts] += e / 2, kerb_x[n_pts] = e;
      float uk = (float)k / steps;
      ry[n_pts] = pc->jump == 1 || pc->jump == 5 ? y0 + pc->rise * uk * uk : pc->jump == 2 ? y0 + pc->rise * (1 - (1 - uk) * (1 - uk)) : ry[n_pts - 1] + pc->rise / steps;
      jump_t[n_pts] = pc->jump;
      float u = (k - 0.5f) / steps;  // the middle of the bend, or on into a kerbed bend the same way next to it
      bool mid = fabsf(u - 0.5f) <= t->kerb / 2 || kerbed_join(t, p, p + (u > 0.5f ? 1 : -1));
      int inside = pc->deg > 0 ? 1 : 2;  // the bends that get kerbs
      kerb_t[n_pts] = pc->deg && pc->size < 150 ? fabsf(pc->deg) < t->kerb_deg ? 16 : mid ? inside : inside << 2 : 0;
      n_pts++;
    }
  }
  for (int i = 0; i < n_pts; i++) {
    int a = i > 0 ? i - 1 : 0, b = i + 1 < n_pts ? i + 1 : n_pts - 1;
    float tx = px[b] - px[a], tz = pz[b] - pz[a], l = sqrtf(tx * tx + tz * tz);
    nx[i] = -tz / l;
    nz[i] = tx / l;
  }
  if (!t->sharp) smooth(ry);
  for (int i = 0; i < n_pts; i++) {
    float turn = 0;
    for (int k = i + 1; k < i + DRS_RUN && k + 1 < n_pts; k++)
      turn += fabsf(wrap_angle(atan2f(px[k + 1] - px[k], pz[k + 1] - pz[k]) - atan2f(px[k] - px[k - 1], pz[k] - pz[k - 1])));
    drs_zone[i] = jump_t[i] || (i + DRS_RUN < n_pts && turn < 0.2f);
  }
  for (int i = 0; i < n_pts; i++) {
    bridge[i] = false;
    for (int j = 0; j < n_pts && !bridge[i]; j++) {
      float r = hw[i] + hw[j] + 2 * WALL_T;
      bridge[i] = abs(i - j) * 3 > r + 12 && ry[j] < ry[i] - BRIDGE_CLEAR / 2 && hypotf(px[i] - px[j], pz[i] - pz[j]) < r;
    }
  }
}

// ---- Car state ----
typedef struct {
  float x, z, heading;
  float vx, vz;      // world velocity: it can point away from the heading when the car slides
  float speed;       // forward speed (along the heading)
  float steer;       // smoothed steering input, -1..1
  float yaw_rate;    // rad/s
  float cam_yaw;     // the camera follows the heading with a little lag
  float wheel_turn;  // wheel spin, for drawing
  bool sliding;
  float phys_acc;    // time not yet simulated
  bool drift;          // brake-tap drift: rear grip reduced until the steering is let go
  float drift_t, drift_calm, brake_t, drift_dir;
  bool hand;           // handbrake held
  float delta;         // front wheel angle, for drawing
  float tc_room;       // traction control: the drive force the rear tyres can take on top of their cornering
  float spin;          // wheelspin: drive asked for past what the rear tyres can take, as a share of their grip
  bool slip[4];        // each tyre (front left, front right, rear left, rear right) past its grip: it leaves marks
  float drift_mix;     // 0..1: the drift's effects fade in and out over 0.2 s
  float drift_target;  // the drift angle being steered to, eased towards the target for this speed
  float y, gx, gz;       // height of the road under the car, and its slope (height gained per unit x, z)
  // air: the rigid body model (air_body) has the car, off the ground or nearly: y, rising at vy, is its own (where
  // the road would be under it at rest), air_pitch (nose up, rad) and air_w its attitude; gx, gz show that attitude
  bool air, contact;     // contact: a wheel on the road
  float vy, air_pitch, air_w, axle_f[2];  // axle_f: the front and rear axles' contact force, per unit of mass
  float air_x, air_z, wheel_v;
  bool drs; float drs_open;  // the flap: 0 shut, 1 open (moving over DRS_T)    // where it left the road
  bool on_kerb;          // wheels on a raised kerb
  // Suspension, stepped with the physics; _v: rates. heave: spring compression past the static ride (the load on
  // the tyres follows it). pitch: share of the load moved onto the front axle. roll: body lean, rad, right side up.
  // ride, kroll, kpitch: the body raised, rolled (right up) and pitched (nose up) by kerbs under its wheels.
  float heave, heave_v, pitch, pitch_v, roll, roll_v, ride, ride_v, kroll, kroll_v, kpitch, kpitch_v;
  float droop;  // 0 on the ground, easing to 1 in the air: the jump travel let out
  float load;            // load on the tyres: 1 on the level, less over a crest, more in a dip
  float vert;            // what the road asks of the load, less 1: speed^2 x its vertical curvature / gravity, and slope
  float kerb_phase;      // where the wheels are along the kerb's bumps (0..1)
  float kerb[4];         // how far a kerb lifts each wheel (front left, front right, rear left, rear right): unsprung
  int pedal;             // for the rear light: -1 braking, 1 accelerating, 0 coasting
  float cam_y;           // the camera's height eases after the car's
  int near_idx;          // nearest route point
  bool running, finished;
  int gates;             // checkpoints passed, in order
  float lap_time, best_time, last_time;
} Car;
static Car car;
static int wall_hits, max_polys;
static int dropped;  // polygons refused for want of room (the self-test wants none)  // self-test statistics
static float top_speed, load_lo = 9, load_hi;  // self-test: the fastest, lightest and heaviest seen
static int slide_frames, drift_frames, air_frames, n_jumps, drs_frames;
static float longest_jump;
static bool was_contact = true;

// Tyre marks: a ring of short ground strips laid by the rear wheels while the car slides
#define MAX_SKIDS 160
static float skid[MAX_SKIDS][6];  // x0, z0, x1, z1, y0, y1
static int n_skids, skid_next;
static bool skid_on[4];
static float skid_last[4][3];  // last mark point of each wheel
static bool tc_on = true;      // traction control (the menu turns it off)

// ---- Ghost: every run is recorded 10 times a second; the best finished run replays as a see-through car.
// Packed in 16-bit numbers: x, z to 1/8 unit, height to 1/100, heading and pitch in the air to 1/10000 rad (pitch
// GROUNDED on the road, where the ghost takes the road's slope). Kept until the app quits.
#define GHOST_HZ 10
#define MAX_GHOST (90 * GHOST_HZ)  // 90 s: a run longer than that keeps only its first 90 s
typedef struct { int16_t x, z, y, h, p; } Sample;
#define GROUNDED INT16_MIN
static Sample rec[MAX_GHOST], ghost[MAX_GHOST];
static int rec_n, ghost_n;
static float race_clock;  // time since the car first moved; keeps going after the finish, so the ghost does too

static void record_sample(void) {
  if (rec_n < MAX_GHOST)
    rec[rec_n++] = (Sample){(int16_t)lrintf(car.x * 8), (int16_t)lrintf(car.z * 8), (int16_t)lrintf(car.y * 100),
                            (int16_t)lrintf(car.heading * 10000), car.air ? (int16_t)lrintf(car.air_pitch * 10000) : GROUNDED};
}

// ---- Saving the ghost and best time, so they outlast the app and its updates: one file per track (by its
// place in TRACKS), kept even if that track's layout is changed
#define SAVE_MAGIC 0x32585041u  // "APX2"; "APX1" files, from before the ghost kept its pitch, are read too
#define SAVE_MAGIC_1 0x31585041u
static char save_name[12] = "apex.bin";  // the calculator's file name for this track's: apex.bin, apex2.bin, ...
typedef struct { uint32_t magic, track; float best; uint32_t n; } SaveHead;
static bool persist;            // off in the self-test
static float finish_delta;      // this run's time minus the record it was racing; 0 if there was none
static bool had_best;           // a record existed at the finish, so finish_delta means something


#if PLATFORM_DEVICE
// The calculator keeps its files (Python scripts and so on) in a 42 KB block of RAM: a magic number, the
// records (store_walk), then the magic again. The firmware's header,
// at the start of the running slot's userland in flash, says where. Every step is checked; anything
// unexpected and nothing is written.
#define STORE_MAGIC 0xEE0BDDBAu
typedef struct {
  uint32_t header;
  char version[8];
  uint8_t* storage;
  uint32_t storage_size;
  uintptr_t apps_flash_start, apps_flash_end, apps_ram_start, apps_ram_end, name_start, name_end;
  uint32_t footer;
} Userland;

static uint8_t* store_buffer(uint32_t* size) {
  uintptr_t me = (uintptr_t)&store_buffer;
  if (me < 0x90000000u || me >= 0x90800000u) return NULL;
  uintptr_t slot = me >= 0x90400000u ? 0x90400000u : 0x90000000u;  // this app runs from the running slot
  for (uintptr_t off = 0x10000; off <= 0x20000; off += 0x10000) {
    const Userland* u = (const Userland*)(slot + off);
    if (u->header != 0xDEC0EDFEu || u->footer != 0xDEC0EDFEu) continue;
    if (me < u->apps_flash_start || me >= u->apps_flash_end) continue;
    uintptr_t s = (uintptr_t)u->storage;
    if (s < 0x20000000u || s >= 0x30000000u || u->storage_size < 4096 || u->storage_size > 65536) return NULL;
    uint32_t m0, m1;
    memcpy(&m0, (void*)s, 4);
    memcpy(&m1, (void*)(s + 4 + u->storage_size), 4);
    if (m0 != STORE_MAGIC || m1 != STORE_MAGIC) return NULL;
    *size = u->storage_size;
    return (uint8_t*)(s + 4);
  }
  return NULL;
}

#endif

static uint16_t rd16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return v; }

// The calculator's file records: [uint16 size][name\0][body] ..., ended by a size of 0.
// Walks them: the end marker's position, and our record's (or NULL). False if the layout is off.
static bool store_walk(uint8_t* buf, uint32_t size, uint8_t** end, uint8_t** mine) {
  uint8_t* p = buf;
  *mine = NULL;
  while (p + 2 <= buf + size) {
    uint16_t sz = rd16(p);
    if (sz == 0) { *end = p; return true; }
    if (sz < 4 || p + sz > buf + size || !memchr(p + 2, 0, sz - 2)) return false;
    if (strcmp((const char*)p + 2, save_name) == 0) *mine = p;
    p += sz;
  }
  return false;
}

static bool store_put(uint8_t* buf, uint32_t size, const void* head, size_t hn, const void* body, size_t bn) {
  uint8_t *end, *mine;
  if (!buf || !store_walk(buf, size, &end, &mine)) return false;
  size_t nn = strlen(save_name) + 1;
  size_t rec = 2 + nn + hn + bn;
  uint32_t old = mine ? rd16(mine) : 0;
  // Fits in the old record (a record lap is shorter, so it always does): write over it, size kept, so no other
  // file moves. The calculator remembers where the last file it looked up sits and reuses that address unchecked.
  if (mine && rec <= old) {
    memcpy(mine + 2 + nn, head, hn);
    memcpy(mine + 2 + nn + hn, body, bn);
    return true;
  }
  if ((end - old) + rec + 2 + 1024 > buf + size) return false;  // keep 1 KB free for the calculator
  // shortcut: growing it (only after a track change) slides later files down; fine unless one was just opened
  if (mine) {  // take the old one out, sliding the later records down
    memmove(mine, mine + old, end + 2 - (mine + old));
    end -= old;
  }
  uint16_t r16 = (uint16_t)rec;
  memcpy(end, &r16, 2);
  memcpy(end + 2, save_name, nn);
  memcpy(end + 2 + nn, head, hn);
  memcpy(end + 2 + nn + hn, body, bn);
  memset(end + rec, 0, 2);
  return true;
}

// Reads the saved head and up to bmax bytes of body; returns the record's size (0: none), which may run past
// the data: a record written over a longer one keeps its size
static size_t store_get(uint8_t* buf, uint32_t size, void* head, size_t hn, void* body, size_t bmax) {
  uint8_t *end, *mine;
  if (!buf || !store_walk(buf, size, &end, &mine) || !mine) return 0;
  size_t nn = strlen(save_name) + 1;
  size_t n = rd16(mine) - 2 - nn;
  if (n < hn || n - hn > bmax) return 0;
  memcpy(head, mine + 2 + nn, hn);
  memcpy(body, mine + 2 + nn + hn, n - hn);
  return n;
}

#if PLATFORM_DEVICE
static bool save_bytes(const void* head, size_t hn, const void* body, size_t bn) {
  uint32_t size = 0;
  uint8_t* buf = store_buffer(&size);
  return store_put(buf, size, head, hn, body, bn);
}
static size_t load_bytes(void* head, size_t hn, void* body, size_t bmax) {
  uint32_t size = 0;
  uint8_t* buf = store_buffer(&size);
  return store_get(buf, size, head, hn, body, bmax);
}
#elif defined(GHOST_FILE)
static const char* ghost_path(void) {  // ghost.bin, ghost2.bin, ...: named as the calculator's apex*.bin
  static char path[1024];
  snprintf(path, sizeof path, "%s", GHOST_FILE);
  snprintf(strrchr(path, '.'), 16, "%s", save_name + 4);
  return path;
}
static bool save_bytes(const void* head, size_t hn, const void* body, size_t bn) {
  FILE* f = fopen(ghost_path(), "wb");
  if (!f) return false;
  bool ok = fwrite(head, 1, hn, f) == hn && fwrite(body, 1, bn, f) == bn;
  return fclose(f) == 0 && ok;
}
static size_t load_bytes(void* head, size_t hn, void* body, size_t bmax) {
  FILE* f = fopen(ghost_path(), "rb");
  if (!f) return 0;
  size_t n = fread(head, 1, hn, f);
  if (n == hn) n += fread(body, 1, bmax, f);
  fclose(f);
  return n;
}
#else
static bool save_bytes(const void* head, size_t hn, const void* body, size_t bn) { return false; }
static size_t load_bytes(void* head, size_t hn, void* body, size_t bmax) { return 0; }
#endif

static float bests[N_TRACKS];  // for the menu

static void save_ghost(void) {
  bests[track] = car.best_time;
  if (!persist) return;
  SaveHead h = {SAVE_MAGIC, (uint32_t)track, car.best_time, (uint32_t)ghost_n};
  save_bytes(&h, sizeof h, ghost, ghost_n * sizeof *ghost);
}

static void load_ghost(void) {
  SaveHead h;
  size_t n = load_bytes(&h, sizeof h, ghost, sizeof ghost);  // straight into the ghost: unused unless it checks out
  bool old = n >= sizeof h && h.magic == SAVE_MAGIC_1;  // 8-byte samples, all on the road
  size_t size = old ? 4 * sizeof(int16_t) : sizeof(Sample);
  if (n < sizeof h || (h.magic != SAVE_MAGIC && !old) || h.n < 2 || h.n > MAX_GHOST || n < sizeof h + h.n * size ||
      !(h.best > 0 && h.best < 1000))
    return;
  if (old)  // spread them out to the new size, from the end so none is overwritten before it's moved
    for (int i = (int)h.n - 1; i >= 0; i--) {
      int16_t q[4];
      memcpy(q, (char*)ghost + i * size, size);
      ghost[i] = (Sample){q[0], q[1], (int16_t)(q[2] * 100 / 256), q[3], GROUNDED};  // their height was to 1/256
    }
  ghost_n = (int)h.n;
  car.best_time = h.best;
}

static void reset_race(void) {
  rec_n = 0;
  race_clock = 0;
  n_skids = skid_next = 0;
  memset(skid_on, 0, sizeof skid_on);
  float best = car.best_time;
  memset(&car, 0, sizeof car);
  car.best_time = best;
  car.x = px[4];  // just behind the start line, which is at point 6
  car.z = pz[4];
  car.heading = car.cam_yaw = atan2f(px[5] - px[3], pz[5] - pz[3]);
  car.near_idx = 4;
  car.y = car.cam_y = ry[4];
}

static float wrap_angle(float a) {
  while (a > 3.14159265f) a -= 6.2831853f;
  while (a < -3.14159265f) a += 6.2831853f;
  return a;
}

// The car touches a wall: (ox, oz) points into it, push is how far to move back out. Bounce a little off it
// and keep most of the speed along it, so glancing hits only scrape.
// How far the car reaches towards a wall with normal (nx, nz): it's a box, so further when it's at an angle
static float car_reach(float nx, float nz) {
  float s = sinf(car.heading), co = cosf(car.heading);
  return CAR_HALF_W * fabsf(co * nx - s * nz) + CAR_HALF_L * fabsf(s * nx + co * nz);
}

static void wall_contact(float ox, float oz, float push) {
  car.x -= ox * push;
  car.z -= oz * push;
  float into = car.vx * ox + car.vz * oz;
  if (into <= 0) return;
  wall_hits++;
  car.vx -= ox * into * 1.3f;  // bounce off a little
  car.vz -= oz * into * 1.3f;
  float keep = 1 - fminf(0.3f, into * 0.02f);  // harder hits cost more speed; glancing ones almost none
  car.vx *= keep;
  car.vz *= keep;
  if (into > 5) {  // a real impact, not a scrape: unsettle the car and swing the nose with the travel
    car.yaw_rate *= 0.6f;
    float vang = atan2f(car.vx, car.vz);
    float turn = wrap_angle(vang - car.heading);  // a head-on hit bounces the car back: no swing then, or it spins round
    if (car.speed > 2 && fabsf(turn) < 1.57f) car.heading = wrap_angle(car.heading + turn * fminf(0.35f, into * 0.03f));
  }
  car.speed = car.vx * sinf(car.heading) + car.vz * cosf(car.heading);
}

static int nearest_point(float x, float z, int around);
// The road surface under (x, z), o to the left of the centre line, near point i: curved between the points (a cubic
// through each end's height and slope) so the slope changes smoothly, not in a step at each point. How far along:
// measured on the car's own line (this stretch moved sideways along each end's normal), so on a bend each stretch
// hands over to the next at the same height, not with a small step every point. Of the stretches either side of
// point i, the one (x, z) is along on that line. Gives the stretch a..a+1, how far along it (t) and the slope along
// the road; returns the height.
static float road_at(float x, float z, int i, float o, int* pa, float* pt, float* along) {
  int a = 0, b = 0;
  float t = 0;
  for (int k = -1; k <= 0; k++) {
    int ka = i + k, kb = ka + 1;
    if (ka < 0 || kb >= n_pts) continue;
    float kx = px[kb] + nx[kb] * o - px[ka] - nx[ka] * o, kz = pz[kb] + nz[kb] * o - pz[ka] - nz[ka] * o, kl2 = fmaxf(kx * kx + kz * kz, 0.01f);
    float kt = ((x - px[ka] - nx[ka] * o) * kx + (z - pz[ka] - nz[ka] * o) * kz) / kl2;
    if (!b || kt >= 0) a = ka, b = kb, t = fmaxf(0, fminf(1, kt));
  }
  float len = hypotf(px[b] - px[a], pz[b] - pz[a]);
  float ma = road_slope(a) * len, mb = road_slope(b) * len, t2 = t * t, t3 = t2 * t;
  *pa = a, *pt = t;
  *along = (ry[a] * (6 * t2 - 6 * t) + ma * (3 * t2 - 4 * t + 1) + ry[b] * (6 * t - 6 * t2) + mb * (3 * t2 - 2 * t)) / len;
  return ry[a] * (2 * t3 - 3 * t2 + 1) + ma * (t3 - 2 * t2 + t) + ry[b] * (3 * t2 - 2 * t3) + mb * (t3 - t2);
}

// The car off the ground, or nearly: a rigid body over two axles, each on a spring and damper (half the heave
// spring each, so at rest it sits as on the ground) pressing on the road under that axle, along the road's normal.
// It pitches as they push, by its inertia; with no wheel down only gravity and the wings act. Sets the load and
// the front axle's share of it (less a half, in front), and the heave the body is drawn with.
// The road under the axle l along the car (pitched by cos ct): its height, and its slope (height per unit x, z)
static float axle_road(float l, float ct, float* sx, float* sz) {
  float ax = car.x + sinf(car.heading) * l * ct, az = car.z + cosf(car.heading) * l * ct, along, t;
  int i = nearest_point(ax, az, car.near_idx), a;
  float g = road_at(ax, az, i, (ax - px[i]) * nx[i] + (az - pz[i]) * nz[i], &a, &t, &along);
  float dl = hypotf(px[a + 1] - px[a], pz[a + 1] - pz[a]);
  *sx = (px[a + 1] - px[a]) / dl * along, *sz = (pz[a + 1] - pz[a]) / dl * along;
  return g;
}

static float downforce(float v);
// Pressed lower into progressive springs (downforce, a dip), the body is stiffer in roll: it leans less for the
// same cornering force, though the load still moves across as much (shift undoes this)
static float roll_stiff(void) { return 1 + ROLL_PROG * fmaxf(0, car.heave) / BUMP; }
enum { K_UP = 1, K_DOWN = 2, K_LEFT = 4, K_RIGHT = 8, K_HAND = 16 };
static void air_body(float h, float* front, int keys) {
  float s = sinf(car.heading), c = cosf(car.heading), ct = cosf(car.air_pitch), st = sinf(car.air_pitch);
  float fv = 0, m = 0, pen_sum = 0, rate_sum = 0, ext = DROOP_AIR * REST * car.droop;  // ext: the jump travel
  for (int k = 0; k < 2; k++) {
    float l = k ? WR : WF, sx, sz, g = axle_road(l, ct, &sx, &sz);
    float pen = g - (car.y + l * st) + REST;  // spring compression
    float rate = sx * car.vx + sz * car.vz - (car.vy + l * ct * car.air_w);  // the road rising under the axle, less the axle
    bool stop = pen > REST + BUMP;  // on the bump stop: stiff, and soaks up the blow rather than throwing the car back up
    float f = pen > -ext ? fmaxf(0, HEAVE_W * HEAVE_W / 2 * (pen + ext + 8 * fmaxf(0, pen - REST - BUMP)) + SUSP_Z * HEAVE_W * rate * (stop ? 4 : 1)) : 0;
    float n = sqrtf(1 + sx * sx + sz * sz);
    car.vx -= f * sx / n * h, car.vz -= f * sz / n * h;  // the normal leans back on an up slope: a down ramp speeds it on
    fv += f / n, m += f / n * l * ct;
    car.axle_f[k] = f;
    pen_sum += fmaxf(pen, -ext), rate_sum += pen > -ext ? rate : 0;
  }
  float vf = car.vx * s + car.vz * c, vl = car.vx * c - car.vz * s, v2 = vf * vf + vl * vl + car.vy * car.vy, v = sqrtf(v2);
  car.vy += (fv - GRAVITY * (1 + downforce(fabsf(vf)) * (1 - DRS_DF * car.drs_open))) * h;
  float off_pitch = car.air_pitch - atan2f(car.vy, fmaxf(fabsf(vf), 1)), off_yaw = atan2f(vl, fmaxf(fabsf(vf), 1));
  float aero = car.axle_f[0] + car.axle_f[1] > 0 ? 0 : 1;  // with a wheel down the tyres have it (as on the ground)
  float dw = keys & K_DOWN ? -car.wheel_v / SPIN_DOWN_T : keys & K_UP ? (WHEEL_MAX - car.wheel_v) / SPIN_UP_T : 0;
  if (car.contact) dw = 0;  // a wheel down: the road holds the wheels to the car's speed
  car.wheel_v += dw * h;
  float ctrl = WHEEL_K * dw;
  car.air_w += (m / PITCH_K2 + aero * (ctrl - AERO_TURN * v2 * sinf(off_pitch) - AERO_DAMP * v * car.air_w)) * h;
  car.yaw_rate += aero * (AERO_TURN * v2 * sinf(off_yaw) - AERO_DAMP * v * car.yaw_rate) * h;
  car.y += car.vy * h, car.air_pitch += car.air_w * h;
  float sum = car.axle_f[0] + car.axle_f[1];
  car.load = fminf(sum / GRAVITY, 2.5f), car.contact = sum > 0;  // the tyres, as on the ground, use no more than 2.5
  car.droop += car.contact ? -car.droop * fminf(1, h / DROOP_OUT) : (1 - car.droop) * fminf(1, h / DROOP_T);
  *front = sum > 0 ? car.axle_f[0] / sum - 0.5f : 0;
  car.heave = fminf(pen_sum / 2 - REST, BUMP), car.heave_v = rate_sum / 2;  // drawn: the wheels hang when nothing presses them
}

static int nearest_point(float x, float z, int around) {
  int best = around;
  float bd = 1e9f;
  for (int k = -6; k <= 6; k++) {
    int i = around + k;
    if (i < 0 || i >= n_pts) continue;
    float d = (px[i] - x) * (px[i] - x) + (pz[i] - z) * (pz[i] - z);
    if (d < bd) { bd = d; best = i; }
  }
  return best;
}


// Tuning: one table, so the Mac build's side panel can change any of these live.
// The car is a "bicycle model": one front and one rear tyre, each making sideways force from its slip angle
// up to a grip limit set by the load on that axle. Mass is 1, so forces are accelerations (units/s^2).
typedef struct { const char *name; float v, lo, hi; } Tune;
enum { T_TOP, T_ENGINE, T_BRAKE, T_COAST, T_GRIP, T_FRONT, T_REAR, T_STIFF, T_SLIDE, T_COMBINED, T_WT, T_INERTIA,
       T_STEER, T_STEER_IN, T_STEER_OUT, T_STEER_FALL, T_ASSIST, T_DRIFT_MAX, T_HOLD, T_DAMP, T_DRIFT_REAR, T_HAND_GRIP, T_HAND_BRAKE, T_SLIDE_LOSS, T_DRIFT_SPEED, T_TURN_FAST, T_CAM, T_DRIFT_GRIP, T_TURN_LOSS, T_DOWNFORCE, T_LAT_WT, T_LAT_FRONT, T_SPIN, T_COUNT };
Tune apex_tune[T_COUNT] = {
    [T_TOP] = {"Top speed", 98.643f, 30, 110},
    [T_ENGINE] = {"Engine power", 33.421f, 10, 70},
    [T_BRAKE] = {"Brake power", 48, 15, 90},
    [T_COAST] = {"Coasting slowdown", 9.801f, 1, 25},
    [T_GRIP] = {"Tyre grip", 73.843f, 15, 110},
    [T_FRONT] = {"Front end grip", 0.91f, 0.6f, 1.4f},
    [T_REAR] = {"Rear grip balance", 0.96f, 0.6f, 1.4f},
    [T_STIFF] = {"Tyre stiffness", 7.2f, 3, 20},
    [T_SLIDE] = {"Grip left when sliding", 0.9f, 0.6f, 1},
    [T_COMBINED] = {"Throttle/brake use up grip", 0.85f, 0, 1.2f},
    [T_WT] = {"Weight transfer", 0.12f, 0, 0.8f},
    [T_INERTIA] = {"Yaw inertia", 1.53f, 0.5f, 4},
    [T_STEER] = {"Max steer angle (rad)", 0.3f, 0.15f, 0.8f},
    [T_STEER_IN] = {"Steer speed in", 4, 1, 12},
    [T_STEER_OUT] = {"Steer speed back to centre", 7, 2, 20},
    [T_STEER_FALL] = {"Speed where steering halves", 120, 5, 120},
    [T_ASSIST] = {"Steering slip limit", 1, 0.5f, 3},
    [T_DRIFT_MAX] = {"Drift angle at 30 (rad)", 0.201f, 0.2f, 1.5f},
    [T_HOLD] = {"Drift angle hold strength", 100, 0, 100},
    [T_DAMP] = {"Fishtail damping", 4, 0, 20},
    [T_DRIFT_REAR] = {"Rear grip in a drift", 0.7f, 0.2f, 1},
    [T_HAND_GRIP] = {"Rear grip on handbrake", 0.3f, 0.05f, 1},
    [T_HAND_BRAKE] = {"Handbrake slowdown", 50, 0, 50},
    [T_SLIDE_LOSS] = {"Speed lost per second sliding", 0.15f, 0, 0.5f},
    [T_TURN_LOSS] = {"Cornering loss (share of sliding)", 0.5f, 0, 1},
    [T_DRIFT_SPEED] = {"Drift angle shrink with speed", 0.8f, 0, 1.5f},
    [T_TURN_FAST] = {"Steering grip at top speed", 0.3f, 0.1f, 1},
    [T_CAM] = {"Camera follow speed", 7.333f, 1, 20},
    [T_DRIFT_GRIP] = {"Grip in a drift (both ends)", 1.25f, 0.6f, 1.6f},  // 1.25: a drift corners about as hard as gripping
    [T_DOWNFORCE] = {"Downforce at top speed (share of weight)", 0.8f, 0, 2},
    [T_LAT_WT] = {"Weight shift side to side", 0.12f, 0, 0.3f},
    [T_LAT_FRONT] = {"Side shift taken by the front", 0.55f, 0.3f, 0.7f},  // more: the front gives up first (understeer)
    [T_SPIN] = {"Wheelspin traction control allows", 0.06f, 0, 1},       // share of the rear grip; 1: hardly any control
};
const int apex_tune_count = T_COUNT;
#define TUNE(k) apex_tune[k].v
#define REVERSE_SPEED 10.0f
#define AXLE 1.2f        // centre of mass to each axle
#define PHYS_DT (1.0f / 120)
#define LOCK 0.9f        // the front wheels' physical steering lock, rad
#define V_MIN 3.0f       // below this the slip angles use V_MIN: they are meaningless at standstill
#define LAUNCH 0.6f      // extra pull at standstill, fading to none at top speed: strong off the line, same top speed; not in a drift, which it would push wide
#define DF_REF 45.0f     // "Tyre grip" is the grip at this speed: downforce makes it less when slower, more when faster
// Downforce: the wings press the car down by this share of its weight at speed v (none when stopped)
static float downforce(float v) { return TUNE(T_DOWNFORCE) * (v / TUNE(T_TOP)) * (v / TUNE(T_TOP)); }
// Grip on a level road at speed v, as the tyres' load-sensitive grip sees it: for the autopilot's corner speeds
__attribute__((unused)) static float grip_at(float v) { return TUNE(T_GRIP) * powf((1 + downforce(v)) / (1 + downforce(DF_REF)), LOAD_SENS); }

// Tyre force from slip angle: linear up to the peak, then easing down to the sliding grip.
// Tyre force: a Magic Formula curve, sin(C atan(B x)). It rises steeply, rounds over at the peak (x = 1, at slip
// angle 1/stiffness) and eases down to "grip left when sliding" at three times the peak angle.
static float tyre(float alpha, float fmax) {
  static float slide = -1, C, B;
  if (TUNE(T_SLIDE) != slide) {  // find the shape C that leaves that much grip at x = 3
    slide = TUNE(T_SLIDE);
    float lo = 1.001f, hi = 1.999f, want = fmaxf(0.6f, fminf(0.999f, slide));
    for (int i = 0; i < 30; i++) {
      C = (lo + hi) / 2;
      if (sinf(C * atanf(3 * tanf(1.5707963f / C))) > want) lo = C; else hi = C;
    }
    B = tanf(1.5707963f / C);
  }
  float x = fabsf(alpha) * TUNE(T_STIFF);
  return (alpha > 0 ? -1 : 1) * sinf(C * atanf(B * x)) * fmax;
}

#if !PLATFORM_DEVICE
static float force_delta = NAN;  // tools/fit only: a fixed front-wheel angle in place of the steering
#endif
static void physics(int keys, float h) {
  float front_air = 0;  // in the air model, the front axle's share of the contact load, less a half
  if (car.air) air_body(h, &front_air, keys);
  float vf = car.vx * sinf(car.heading) + car.vz * cosf(car.heading);
  float vl = car.vx * cosf(car.heading) - car.vz * sinf(car.heading);
  float w = car.yaw_rate;

  // Steering input eases in and out
  float target = keys & K_LEFT ? -1.0f : keys & K_RIGHT ? 1.0f : 0.0f;
  float rate = (target == 0 || target * car.steer < 0 ? TUNE(T_STEER_OUT) : TUNE(T_STEER_IN)) * h;
  car.steer += fmaxf(-rate, fminf(rate, target - car.steer));

  // Load: the springs carry the body over the road, which asks for 1 + vert of the car's weight (less over a
  // crest, more in a dip). Short of 1 that eases towards a floor, so the car goes light but stays on the road;
  // the springs and dampers spread any change out, so grip fades in and out instead of snapping.
  if (!car.air) {
    float want = 1 + car.vert;
    if (want < 1) want = LOAD_MIN + (1 - LOAD_MIN) * expf((want - 1) / (1 - LOAD_MIN));
    want += downforce(fabsf(vf)) * (1 - DRS_DF * car.drs_open);  // the wings: pressed into the springs, so the body squats at speed
    want = fminf(want, 2.5f);
    spring(&car.heave, &car.heave_v, GRAVITY * (want - 1) / (HEAVE_W * HEAVE_W), HEAVE_W, SUSP_Z, h);
    if (car.heave > BUMP) car.heave = BUMP, car.heave_v = fminf(car.heave_v, 0);  // on the bump stops (after a landing)
    car.load = fmaxf(0.8f * LOAD_MIN, fminf(2.5f, 1 + (HEAVE_W * HEAVE_W * car.heave + 2 * SUSP_Z * HEAVE_W * car.heave_v) / GRAVITY));
  }
  float grip_l = TUNE(T_GRIP) * powf(car.load / (1 + downforce(DF_REF)), LOAD_SENS);
  float foot = fminf(TUNE(T_BRAKE), grip_l);  // the tyres can't brake harder than they grip: light, they brake less

  // Longitudinal: engine (rear wheels), brakes, drag
  float drive = 0, brake = 0, top = TUNE(T_TOP);
  if (keys & K_UP) {
    if (vf < -0.5f) brake = foot;
    else drive = TUNE(T_ENGINE) * fmaxf(0, 1 - (vf / top) * (vf / top)) * (1 + LAUNCH * (1 - car.drift_mix) * fmaxf(0, 1 - vf / top));
    // traction control, as on a modern car: power is cut to what the rear tyres have spare from cornering, and
    // a little more, so the wheels can spin a touch. Off in a drift or on the handbrake: the power holds a slide.
    if (tc_on && car.drift_mix < 0.5f && !(keys & K_HAND)) drive = fminf(drive, car.tc_room);
  } else if (keys & K_DOWN) {
    if (vf > 0.5f) brake = foot;
    else if (vf > -REVERSE_SPEED) drive = -12;
  }
  car.drs = drs_zone[car.near_idx] && !car.finished && (car.air || !(keys & (K_DOWN | K_HAND)));  // lifting off keeps it open: only the brakes shut it
  car.drs_open = fmaxf(0, fminf(1, car.drs_open + (car.drs ? h : -h) / 0.15f));
  float drag = TUNE(T_COAST) * (0.3f + 0.7f * (1 - DRS_DRAG * car.drs_open) * (vf / top) * (vf / top));
  if ((keys & K_HAND) && fabsf(vf) > 0.5f) brake += TUNE(T_HAND_BRAKE);  // locked rear wheels
  if (car.air) brake = fminf(brake, grip_l);  // a wheel off the road brakes nothing
  car.pedal = brake > 0 ? -1 : drive != 0 ? 1 : 0;
  float ax_drag = -(vf > 0 ? 1 : -1) * (brake + (fabsf(vf) > 0.1f ? drag : 0)), ax = drive + ax_drag;

  // Weight moves to the rear under power and to the front under braking: the body pitches on its springs towards
  // the share the tyres' force asks for. (A slope adds none of its own: gravity acts at the centre of mass.)
  float pitch_want = car.load > 0.05f ? -TUNE(T_WT) * ax / grip_l : 0;  // (on the ground the load is never that low)
  spring(&car.pitch, &car.pitch_v, pitch_want, PITCH_W, SUSP_Z, h);
  float grip = grip_l * (car.on_kerb ? KERB_GRIP : 1), front = fmaxf(car.air ? 0 : 0.25f, fminf(car.air ? 1 : 0.75f, 0.5f + car.pitch + front_air));
  float ff_max = grip * front * TUNE(T_FRONT), fr_max = grip * (1 - front) * TUNE(T_REAR);
  // Cornering moves load onto the outside wheels (the body's lean says how hard it is cornering), which costs the axle that takes more of the shift gives up first
  // each axle some grip; the axle that takes more of the shift gives up first. tg[]: each tyre's share of its
  // axle's grip, so a light inside wheel breaks away first. The outside is the side the body leans to.
  float shift = TUNE(T_LAT_WT) * fabsf(car.roll) * roll_stiff() / ROLL_GAIN * TUNE(T_GRIP) / GRAVITY, tg[4];
  for (int i = 0; i < 4; i++) {
    float d = fminf(0.45f, 2 * (i < 2 ? TUNE(T_LAT_FRONT) : 1 - TUNE(T_LAT_FRONT)) * shift);
    tg[i] = powf(0.5f + ((i & 1) == (car.roll > 0)) * 2 * d - d, LOAD_SENS) / (2 * powf(0.5f, LOAD_SENS));
  }
  ff_max *= tg[0] + tg[1], fr_max *= tg[2] + tg[3];
  for (int i = 0; i < 4; i++) tg[i] /= i < 2 ? tg[0] + tg[1] : tg[2] + tg[3];
  // Friction circle: driving and braking use up some of each tyre's sideways grip
  // Brake-tap drift: a short dab of brake (released within 0.35 s) while steering at speed loosens the rear
  // and keeps it loose while the steering is held. Letting go of the steering, or slowing right down, ends it.
  // Holding the brake longer is ordinary braking.
  bool steering = fabsf(car.steer) > 0.3f;
  if (keys & K_DOWN) car.brake_t += h;
  else {
    if (!car.drift && car.brake_t > 0 && car.brake_t < 0.35f && steering && vf > 12)
      car.drift = true, car.drift_t = car.drift_calm = 0, car.drift_dir = car.steer > 0 ? 1 : -1;
    car.brake_t = 0;
  }
  // Handbrake: the locked rear wheels slide while it's held; let go while steering and the drift carries on
  if (keys & K_HAND) car.hand = true;
  else if (car.hand) {
    car.hand = false;
    if (!car.drift && steering && vf > 12) car.drift = true, car.drift_t = car.drift_calm = 0, car.drift_dir = car.steer > 0 ? 1 : -1;
  }
  if (car.drift) {
    car.drift_t += h;
    // it ends once the steering is let go or turned the other way, or the car has stopped sliding, for a moment
    bool holding = steering && car.steer * car.drift_dir > 0;
    bool gripping = car.drift_t > 0.6f && fabsf(atan2f(vl, fmaxf(fabsf(vf), V_MIN))) < 0.5f * car.drift_target;  // well short of its angle
    car.drift_calm = holding && !gripping ? 0 : car.drift_calm + h;
    if (car.drift_calm > 0.25f || vf < 6) car.drift = false;
  }
  car.drift_mix += fmaxf(-h / 0.2f, fminf(h / 0.2f, (car.drift ? 1.0f : 0.0f) - car.drift_mix));
  fr_max *= 1 + (TUNE(T_DRIFT_REAR) - 1) * car.drift_mix;
  float drift_grip = 1 + (TUNE(T_DRIFT_GRIP) - 1) * car.drift_mix;  // more grip in a drift: a tighter line
  ff_max *= drift_grip, fr_max *= drift_grip;
  if (keys & K_HAND) fr_max *= TUNE(T_HAND_GRIP);
  float use = TUNE(T_COMBINED), bf = brake * front * use, br = brake * (1 - front) * use;  // drive: see wheelspin
  // Friction circle per tyre: the brakes take half an axle's braking from each wheel, so a light one locks first
  bool lock[4];
  for (int i = 0; i < 4; i++) {
    float g = tg[i] * (i < 2 ? ff_max : fr_max), b = (i < 2 ? bf : br) / 2;
    lock[i] = b > 0.98f * g;
    tg[i] = sqrtf(fmaxf(0.04f * g * g, g * g - b * b));
  }
  ff_max = tg[0] + tg[1], fr_max = tg[2] + tg[3];

  // Steering: the wheels never point further than just past the peak slip from where the front is travelling,
  // so holding a key gives the most cornering the tyres have, never a washed-out plough.
  float cmd = TUNE(T_STEER) * car.steer / (1 + fabsf(vf) / TUNE(T_STEER_FALL));
  float vmag = fmaxf(fabsf(vf), V_MIN);
  float travel = atan2f(vl + w * AXLE, vmag) * (vf >= 0 ? 1 : -1), lim = TUNE(T_ASSIST) / TUNE(T_STIFF);
  // Above 30 the keys use less of the front tyres' grip, down to the set share at top speed, so the car turns
  // less when fast. Not in a drift.
  float fast = fmaxf(0, fminf(1, (fabsf(vf) - 30) / fmaxf(1, top - 30)));
  lim *= 1 - (1 - TUNE(T_TURN_FAST)) * fast * (1 - car.drift_mix);
  // Automatic countersteer: the command is relative to where the car is sliding, so with no key held the
  // front wheels follow the travel and a slide straightens out; steering away from the slide deepens it.
  float slip_body = atan2f(vl, vmag) * (vf >= 0 ? 1 : -1);
  float delta = fmaxf(travel - lim, fminf(travel + lim, cmd + slip_body));
  delta = fmaxf(-LOCK, fminf(LOCK, delta));
#if !PLATFORM_DEVICE
  if (force_delta == force_delta) delta = force_delta;
#endif
  car.delta = delta;  // the window may countersteer past your steering, up to full lock

  // Slip angles and tyre forces (front force is perpendicular to the steered wheel)
  float cd = cosf(delta), sd = sinf(delta), fl = vl + w * AXLE;
  float par = vf * cd + fl * sd, perp = fl * cd - vf * sd;
  float a_f = atan2f(perp, fmaxf(fabsf(par), V_MIN)), a_r = atan2f(vl - w * AXLE, vmag);
  float Ff = tyre(a_f, ff_max), Fr = tyre(a_r, fr_max);
  // Wheelspin: the rear tyres share their grip between cornering and drive. Drive past what's spare spins the
  // wheels: the tyres slide, so they grip less, and what grip they have goes mostly to pushing, not cornering.
  // The differential gives each rear wheel half the drive, so the lighter inside wheel spins up first.
  if (car.air) drive = fmaxf(-fr_max, fminf(fr_max, drive));  // rear wheels off the road push nothing, even drifting
  float push = fabsf(drive) * use, fx = 0, fy = 0, spin[2], room = 1e9f;
  for (int i = 0; i < 2; i++) {
    float g = tg[2 + i], y = Fr * g / fmaxf(fr_max, 1e-3f), spare = sqrtf(fmaxf(0, g * g - y * y)), x = push / 2;
    room = fminf(room, spare + TUNE(T_SPIN) * g);  // traction control watches the wheel nearer spinning
    spin[i] = fmaxf(0, x - spare) / fmaxf(g, 0.5f);
    if (spin[i] > 0) {
      float total = g * (1 - (1 - TUNE(T_SLIDE)) * fminf(1, spin[i] / 0.3f)), m = hypotf(x, y);
      x *= total / m, y *= total / m;
    }
    fx += x, fy += y;
  }
  car.tc_room = 2 * room / use;
  car.spin = fmaxf(spin[0], spin[1]);
  fx = (drive < 0 ? -fx : fx) / use, Fr = fy;
  // A drift is its own held slide (the assist steers it to its angle), with the power pushing it along in full
  // and the drive only narrowing the rear's grip: it keeps that, fading to wheelspin as the drift fades
  if (car.drift_mix > 0) {
    float slide = tyre(a_r, sqrtf(fmaxf(0.04f * fr_max * fr_max, fr_max * fr_max - push * push)));
    fx += (drive - fx) * car.drift_mix, Fr += (slide - Fr) * car.drift_mix;
    car.spin *= 1 - car.drift_mix;
  }
  // the body leans out of the corner; and it follows the wheels over kerbs, lifted, rolled and pitched by them
  float roll_want = ROLL_GAIN * (Ff * cd + Fr) / TUNE(T_GRIP) / roll_stiff();  // squatting (downforce) stiffens it
  spring(&car.roll, &car.roll_v, roll_want, ROLL_W, SUSP_Z, h);
  const float* k = car.kerb;
  spring(&car.ride, &car.ride_v, (k[0] + k[1] + k[2] + k[3]) / 4, KERB_FOLLOW, KERB_Z, h);
  spring(&car.kroll, &car.kroll_v, atanf((k[1] + k[3] - k[0] - k[2]) / (4 * WX)), KERB_FOLLOW, KERB_Z, h);
  spring(&car.kpitch, &car.kpitch_v, KERB_PITCH * atanf((k[0] + k[1] - k[2] - k[3]) / (2 * (WF - WR))), KERB_FOLLOW, KERB_Z, h);
  float peak = 1 / TUNE(T_STIFF);
  car.sliding = fabsf(vf) > 5 && car.load > 0.05f && (car.drift || (keys & K_HAND) || car.spin > 0.1f || fabsf(a_r) > 1.3f * peak || fabsf(a_f) > 2.0f * peak);
  // which tyres are past their grip: they leave marks
  bool rear_out = car.drift || (keys & K_HAND) || fabsf(a_r) > 1.3f * peak;
  for (int i = 0; i < 4; i++)
    car.slip[i] = fabsf(vf) > 5 && car.load > 0.05f && (lock[i] || (i < 2 ? fabsf(a_f) > 2.0f * peak : rear_out || spin[i - 2] * (1 - car.drift_mix) > 0.1f));

  // Integrate in the car's (rotating) frame
  float nvf = vf + (fx + ax_drag - Ff * sd + w * vl) * h;
  if (brake > 0 && nvf * vf < 0) nvf = 0;  // brakes stop the car; they don't reverse it
  vl += (Ff * cd + Fr - w * vf) * h;
  vf = nvf;
  if (car.sliding) {  // scrubbing tyres bleed speed gradually: the set fraction over each second of sliding
    float keep = powf(1 - TUNE(T_SLIDE_LOSS), h);
    vf *= keep, vl *= keep;
  } else {  // gripping round a corner costs part of that, in proportion to how hard the tyres are pulling
    float load = fminf(1, fabsf(Ff * cd + Fr) / fmaxf(grip, 1e-3f));
    float keep = powf(1 - TUNE(T_SLIDE_LOSS) * TUNE(T_TURN_LOSS) * load, h);
    vf *= keep, vl *= keep;
  }
  // Fishtail damping: resist rotating faster or slower than the travel direction is turning. A steady turn or
  // a held drift has the two equal, so only the tail swinging back and forth is damped.
  float path_rate = (Ff * cd + Fr) / fmaxf(fabsf(vf), V_MIN) * (vf >= 0 ? 1 : -1);
  float damp = -TUNE(T_DAMP) * (w - path_rate);
  // Drift angle: keys can't countersteer finely, so in a drift the car is steered to an angle that suits its
  // speed (wide when slow, shallow when fast): a spring towards that angle, damped just short of critical so it
  // settles without wobbling. Outside a drift it only stops the car rotating past the limit.
  float speed = hypotf(vf, vl), max_angle = TUNE(T_DRIFT_MAX) * powf(30 / fmaxf(speed, 10), TUNE(T_DRIFT_SPEED));
  max_angle = fmaxf(0.15f, fminf(1.4f, max_angle));
  float beta = atan2f(vl, fmaxf(fabsf(vf), V_MIN)), hold = 0;
  // the target starts at the car's current angle and eases to the speed's angle, so a drift starts smoothly
  car.drift_target += ((car.drift ? max_angle : fabsf(beta)) - car.drift_target) * fminf(1, h / 0.3f);
  if (fabsf(vf) > V_MIN) {
    float k = TUNE(T_HOLD), err = beta + car.drift_dir * car.drift_target;  // steering right: the angle is negative
    hold = car.drift_mix * (k * err - 1.6f * sqrtf(k) * (w - path_rate));
    float over = fabsf(beta) - max_angle;
    if (over > 0) {
      float lim_hold = TUNE(T_HOLD) * over * (beta > 0 ? 1 : -1);
      if (w * beta < 0) lim_hold -= w * TUNE(T_HOLD) * 0.1f;  // and damp rotation that would widen the angle
      hold += (1 - car.drift_mix) * lim_hold;
    }
  }
  car.yaw_rate = w + ((AXLE * Ff * cd - AXLE * Fr) / TUNE(T_INERTIA) + (hold + damp) * (car.air ? fminf(1, car.load) : 1)) * h;  // tyre assists: as much as the wheels are down
  if (fabsf(vf) < 0.3f && !(keys & (K_UP | K_DOWN))) vl *= 0.9f, car.yaw_rate *= 0.9f;  // settle when parked
  car.heading = wrap_angle(car.heading + car.yaw_rate * h);
  car.vx = sinf(car.heading) * vf + cosf(car.heading) * vl;
  car.vz = cosf(car.heading) * vf - sinf(car.heading) * vl;
  if (!car.air) car.vx -= GRAVITY * car.gx * h, car.vz -= GRAVITY * car.gz * h;  // downhill (in the air: air_body)
  car.x += car.vx * h;
  car.z += car.vz * h;
  car.speed = vf;
}

static void step(int keys, float dt) {
  if (!car.running && (keys & K_UP)) car.running = true;

  // Fixed physics steps: the same handling at the calculator's frame rate as at 60 fps
  car.phys_acc += dt;
  while (car.phys_acc >= PHYS_DT) {
    physics(keys, PHYS_DT);
    car.phys_acc -= PHYS_DT;
  }
  float vf = car.speed;
  slide_frames += car.sliding;
  drift_frames += car.drift;
  if (vf > top_speed) top_speed = vf;
  load_lo = fminf(load_lo, car.load), load_hi = fmaxf(load_hi, car.load);
  car.wheel_turn += vf * dt / 0.42f;
  car.cam_yaw += wrap_angle(car.heading - car.cam_yaw) * fminf(1, TUNE(T_CAM) * dt);
  car.cam_yaw = wrap_angle(car.cam_yaw);
  car.cam_y += (car.y - car.cam_y) * fminf(1, 10 * dt);

  // Lay tyre marks from each tyre past its grip: firm straight braking leaves none
  float s = sinf(car.heading), co = cosf(car.heading);
  for (int w = 0; w < 4; w++) {
    bool marking = car.slip[w] && fabsf(vf) > 3;
    float lx = w & 1 ? WX : -WX, lz = w < 2 ? WF : WR;
    float wx = car.x + lx * co + lz * s, wz = car.z - lx * s + lz * co;
    float wy = car.y + car.gx * (wx - car.x) + car.gz * (wz - car.z);
    if (!marking || !skid_on[w]) {
      skid_on[w] = marking;
      skid_last[w][0] = wx;
      skid_last[w][1] = wz;
      skid_last[w][2] = wy;
      continue;
    }
    float dx = wx - skid_last[w][0], dz = wz - skid_last[w][1];
    if (dx * dx + dz * dz < 0.8f * 0.8f) continue;
    float* m = skid[skid_next];
    m[0] = skid_last[w][0]; m[1] = skid_last[w][1]; m[2] = wx; m[3] = wz; m[4] = skid_last[w][2]; m[5] = wy;
    skid_next = (skid_next + 1) % MAX_SKIDS;
    if (n_skids < MAX_SKIDS) n_skids++;
    skid_last[w][0] = wx;
    skid_last[w][1] = wz;
    skid_last[w][2] = wy;
  }

  car.near_idx = nearest_point(car.x, car.z, car.near_idx);

  // Walls: measure against the nearest centreline segment (not just a point), with that stretch's width
  float best_d = 1e9f, side = 0, wnx = 0, wnz = 0, lim = 0, s_at = 0, s_len = 1;  // s_at: how far along it
  int seg = 1;  // the end point of the nearest segment: its kerbs
  for (int k = -1; k <= 0; k++) {
    int a = car.near_idx + k, b = a + 1;
    if (a < 0 || b >= n_pts) continue;
    float sx = px[b] - px[a], sz = pz[b] - pz[a], len2 = sx * sx + sz * sz;
    float t = fmaxf(0, fminf(1, ((car.x - px[a]) * sx + (car.z - pz[a]) * sz) / len2));
    float cx = px[a] + sx * t, cz = pz[a] + sz * t, len = sqrtf(len2);
    float lnx = -sz / len, lnz = sx / len;  // left normal of this segment
    float d = (car.x - cx) * (car.x - cx) + (car.z - cz) * (car.z - cz);
    if (d < best_d) {
      best_d = d, side = (car.x - cx) * lnx + (car.z - cz) * lnz, wnx = lnx, wnz = lnz, seg = b;
      s_at = ((car.x - px[a]) * sx + (car.z - pz[a]) * sz) / len, s_len = len;
      lim = hw[a] + (hw[b] - hw[a]) * t;
    }
  }
  float gy;  // the road's height under the car
  {
    // the road surface here (road_at); the slope the car feels is the centre line's: on the inside of a tight
    // climbing bend the road is steeper still, and feeling that would stall a car on the inside of Flow's corkscrew
    int a;
    float t, along;
    gy = road_at(car.x, car.z, car.near_idx, side, &a, &t, &along);
    int b = a + 1;
    float len = hypotf(px[b] - px[a], pz[b] - pz[a]);
    float gx = (px[b] - px[a]) / len * along, gz = (pz[b] - pz[a]) / len * along;
    // and how it bends up or down: the change of slope at each end of the segment, per unit along
    float ca = 0, cb = 0;
    for (int e = 0; e < 2; e++) {
      int i = e ? b : a;
      if (i < 1 || i + 1 >= n_pts) continue;
      float l0 = hypotf(px[i] - px[i - 1], pz[i] - pz[i - 1]), l1 = hypotf(px[i + 1] - px[i], pz[i + 1] - pz[i]);
      float c = ((ry[i + 1] - ry[i]) / l1 - (ry[i] - ry[i - 1]) / l0) / (0.5f * (l0 + l1));
      if (e) cb = c; else ca = c;
    }
    float vs = (car.vx * (px[b] - px[a]) + car.vz * (pz[b] - pz[a])) / len;  // speed along the road
    car.vert = 1 / sqrtf(1 + along * along) - 1 + vs * vs * (ca + (cb - ca) * t) / GRAVITY;
    float hs = sinf(car.heading), hc = cosf(car.heading), ahead = 0;  // the sharpest crest under the wheels, or just ahead of them
    for (int i = car.near_idx - 1; i <= car.near_idx + 2; i++) {
      if (i < 1 || i + 1 >= n_pts) continue;
      float l0 = hypotf(px[i] - px[i - 1], pz[i] - pz[i - 1]), l1 = hypotf(px[i + 1] - px[i], pz[i + 1] - pz[i]);
      ahead = fminf(ahead, ((ry[i + 1] - ry[i]) / l1 - (ry[i] - ry[i - 1]) / l0) / (0.5f * (l0 + l1)));
    }
    float need = fminf(1 + car.vert, 1 / sqrtf(1 + along * along) + vs * vs * ahead / GRAVITY);  // of its weight, the least
    if (!car.air && need < AIR_LOAD) {
      // the road asks little of the car's weight, so it may leave it: the rigid body takes over, moving as the
      // car was (rising and turning with the road, the springs as they were); its wheels decide when it's off
      // its attitude is the line between the road under its axles, turning as the slopes under them differ
      float fx, fz, rx, rz, gf = axle_road(WF, 1, &fx, &fz), gr = axle_road(WR, 1, &rx, &rz), sl = (gf - gr) / (WF - WR);
      float vf_ = fx * car.vx + fz * car.vz, vr_ = rx * car.vx + rz * car.vz;  // each axle's road rising, per second
      car.air = true, car.wheel_v = fabsf(car.speed), car.air_pitch = atanf(sl), car.air_w = (vf_ - vr_) / (WF - WR) / (1 + sl * sl);
      car.y = gr - WR * sl - car.heave, car.vy = vr_ - WR * (vf_ - vr_) / (WF - WR) - car.heave_v;
    } else if (car.air && car.axle_f[0] > 0.25f * GRAVITY && car.axle_f[1] > 0.25f * GRAVITY && need > AIR_LOAD + 0.1f && car.droop < 0.05f) {
      car.air = false, car.droop = 0;  // both axles firmly down where the road holds the car: back on the springs (air_body set them)
    }
    if (car.air) {
      float tp = tanf(fmaxf(-1.3f, fminf(1.3f, car.air_pitch)));
      car.gx = tp * hs, car.gz = tp * hc;
    } else {
      car.y = gy, car.gx = gx, car.gz = gz, car.contact = true;
    }
    // self-test: flight, wheel to wheel
    air_frames += !car.contact;
    if (!car.contact && was_contact) car.air_x = car.x, car.air_z = car.z;
    if (car.contact && !was_contact) {
      float d = hypotf(car.x - car.air_x, car.z - car.air_z);
      n_jumps += d > 1, longest_jump = fmaxf(longest_jump, d);
#if !PLATFORM_DEVICE
      if (getenv("RACER_JUMPS")) printf("jump: %.1f long at %.1f, pt %d, landed at %.2f s\n", d, car.speed, car.near_idx, car.lap_time);
#endif
    }
    was_contact = car.contact;
    drs_frames += car.drs_open > 0.5f;
  }
  float edge = lim, sgn = side > 0 ? 1.0f : -1.0f;
  lim -= car_reach(wnx, wnz);
  if (fabsf(side) > lim && car.y - gy < WALL_H) wall_contact(wnx * sgn, wnz * sgn, fabsf(side) - lim);
  // raised kerbs: each wheel rises as far up the kerb's ramp as it sits (the ramp's foot KERB_W in from the
  // edge, its top 0.4 KERB_W in), rattling with speed; any wheel on one costs a little grip
  car.on_kerb = false;
  float hs = sinf(car.heading), hc = cosf(car.heading);
  for (int w = 0; w < 4; w++) {
    float lx = w & 1 ? WX : -WX, lz = w >> 1 ? WR : WF;
    float dx = lx * hc + lz * hs, dz = -lx * hs + lz * hc;
    float off = side + dx * wnx + dz * wnz, at = s_at + dx * wnz - dz * wnx;  // across the road (+ left), and along
    int ws = at > s_len ? (seg + 1 < n_pts ? seg + 1 : seg) : at < 0 && seg > 1 ? seg - 1 : seg;  // the wheel's own stretch
    float up = fminf(1, fmaxf(0, (fabsf(off) - (edge - KERB_W - kerb_x[ws])) / (0.6f * KERB_W)));
    car.kerb[w] = !car.air && kerb_t[ws] & (off > 0 ? 1 : 2) ? up * KERB_H : 0;
    car.on_kerb |= car.kerb[w] > 0;
  }
  car.kerb_phase = car.on_kerb ? fmodf(car.kerb_phase + fabsf(car.speed) * dt / 6, 1) : 0;  // a bump per red and white pair
  for (int w = 0; w < 4; w++)  // the rear wheels meet each bump a wheelbase after the front ones
    car.kerb[w] *= 1 - KERB_BUMP + KERB_BUMP * sinf(6.2831853f * (car.kerb_phase - (w >> 1) * (WF - WR) / 6));
  // end walls behind the start and after the run-off
  for (int e = 0; e < 2; e++) {
    int i = e ? n_pts - 1 : 0, j = e ? n_pts - 2 : 1;
    if (e ? car.near_idx < n_pts - 6 : car.near_idx > 5) continue;  // only near that end
    float tx = px[i] - px[j], tz = pz[i] - pz[j], l = sqrtf(tx * tx + tz * tz);  // pointing out of the road
    float out = ((car.x - px[i]) * tx + (car.z - pz[i]) * tz) / l + car_reach(tx / l, tz / l);
    if (out > 0) wall_contact(tx / l, tz / l, out);
  }

  // Checkpoints in order, then the finish
  if (car.running) {
    race_clock += dt;
    if (!car.finished) {
      car.lap_time += dt;
      while (rec_n < MAX_GHOST && rec_n <= car.lap_time * GHOST_HZ) record_sample();
    }
  }
  if (car.gates < N_CPS && car.near_idx >= gate_idx[car.gates]) car.gates++;
  if (car.gates == N_CPS && !car.finished && car.near_idx >= gate_idx[N_CPS]) {
    car.finished = true;
    car.last_time = car.lap_time;
    had_best = car.best_time > 0;
    finish_delta = had_best ? car.lap_time - car.best_time : 0;
    if (car.best_time == 0 || car.lap_time < car.best_time) {
      car.best_time = car.lap_time;
      record_sample();  // the finish itself
      memcpy(ghost, rec, rec_n * sizeof *rec);
      ghost_n = rec_n;
      save_ghost();
    }
  }
}

// ---- Camera and polygons ----
static v3 cam_pos, cam_r, cam_u, cam_f, cam_flat;  // cam_flat: the forward direction, level
static float horizon_y;
static const v3 LIGHT = {0.42f, 0.82f, -0.38f};

static void setup_camera(void) {
  float fx = sinf(car.cam_yaw), fz = cosf(car.cam_yaw);
  float ahead = car.gx * fx + car.gz * fz;  // look along the slope, not into it
  cam_pos = (v3){car.x - fx * 8.0f, car.cam_y + 3.4f, car.z - fz * 8.0f};  // straight behind, whatever the heading
  v3 target = {car.x + fx * 4.0f, car.cam_y + 0.8f + ahead * 4.0f, car.z + fz * 4.0f};
  cam_f = vnorm(vsub(target, cam_pos));
  cam_r = vnorm((v3){cam_f.z, 0, -cam_f.x});
  cam_u = vcross(cam_f, cam_r);
  cam_flat = vnorm((v3){cam_f.x, 0, cam_f.z});
  horizon_y = VIEW_CY - FOCAL * vdot(cam_flat, cam_u) / vdot(cam_flat, cam_f);
}

#ifndef MAX_POLYS
#define MAX_POLYS 1700
#endif
#define MAX_CORNERS (MAX_POLYS * 9 / 2)  // most polygons are quads; a few clipped ones have more
#define MAX_V 7    // a hexagon (wheel rim) cut by the near plane: 7 corners
#define GUARD 1700 // corners are kept within this many pixels of the screen: (W + GUARD) * 16 fits in an int16
#ifndef CORNER_INT
#define CORNER_INT int16_t
#endif
typedef struct { CORNER_INT x, y; } Corner;  // screen position, 1/16 pixel
typedef struct {
  uint32_t sort;  // painter's order, see sort_key
  int16_t ymin, ymax;  // rows covered, rounded outwards
  uint16_t first;      // its corners: corners[first .. first + n)
  color c;
  uint8_t n, layer, dither;  // dither: every other pixel, see-through
} Poly;
static Poly polys[MAX_POLYS];
static Corner corners[MAX_CORNERS];
static int n_corners;
static uint16_t order[MAX_POLYS];
static int n_polys;
#define NO_KEY -1e9f
// While set, every polygon sorts by this depth: a car part's centre, or a stretch of track's, so the kerbs and
// walls of one stretch draw over its road and the whole stretch hides behind nearer ones (over a crest, say)
static float part_key = NO_KEY;
static bool poly_dither;

// Painter's order as one number, drawn smallest first: the car group last; then by part (key: the depth of the
// whole part, so a car's parts sort as solids and a stretch of track as one), far to near; within a part
// road, then marks, then walls; then far to near. Keys to 1/64 unit, depths to 1/8, up to ~1000 units away.
static uint32_t sort_key(int layer, float key, float depth) {
  uint32_t k = (uint32_t)fminf(fmaxf(key * 64 + 2048, 0), 65535);  // a little below 0: parts drawn just after
  uint32_t d = (uint32_t)fminf(fmaxf(depth * 8 + 64, 0), 8191);
  return (uint32_t)(layer == 3) << 31 | (65535 - k) << 15 | (uint32_t)(layer & 3) << 13 | (8191 - d);
}

// Emit a convex world-space polygon: near-clip, project, fog.
// Keep the part of a screen polygon where s * x (axis 0) or s * y (axis 1) is at most lim
static int clip_screen(float* x, float* y, int n, int axis, float s, float lim) {
  float ox[MAX_V + 4], oy[MAX_V + 4];
  int m = 0;
  for (int i = 0; i < n; i++) {
    int k = i + 1 < n ? i + 1 : 0;
    float a = s * (axis ? y[i] : x[i]) - lim, b = s * (axis ? y[k] : x[k]) - lim;
    if (a <= 0) ox[m] = x[i], oy[m] = y[i], m++;
    if ((a <= 0) != (b <= 0)) {
      float t = a / (a - b);
      ox[m] = x[i] + (x[k] - x[i]) * t, oy[m] = y[i] + (y[k] - y[i]) * t, m++;
    }
  }
  memcpy(x, ox, sizeof(float) * m), memcpy(y, oy, sizeof(float) * m);
  return m;
}

// Profiling build (make device-profile): where each frame's time goes, shown in the HUD. Millisecond ticks,
// summed over a second of frames: a phase shorter than a tick still averages out right.
#ifdef PROFILE
enum { PR_PHYS, PR_SCENE, PR_SORT, PR_FILL, PR_PUSH, PR_HUD, PR_TRACK, PR_CAR, PR_N };
static int prof_mode, prof_polys;  // held keys: 1 skips the polygons, 2 works them out but keeps none, 3 builds the
                                   // scene twice and times the second (warm caches), 4 times a clock check
static uint32_t prof_clock, prof_mem;        // ms for 100M dependent adds: 182 at 550 MHz
// Saved each second to the calculator file apexp.bin, read back over USB: the last 64 seconds
typedef struct { uint8_t mode, fps; uint16_t polys, v[PR_N]; } ProfSample;
static struct { uint32_t magic, next, clock; } prof_head = {0x46525041u, 0, 0};  // "APRF"
static ProfSample prof_log[64];
static uint32_t prof_ms[PR_N], prof_shown[PR_N];
static uint64_t prof_t;
#define PROF_START() (prof_t = eadk_timing_millis())
#define PROF(k) do { uint64_t t_ = eadk_timing_millis(); prof_ms[k] += (uint32_t)(t_ - prof_t); prof_t = t_; } while (0)
#else
#define PROF_START()
#define PROF(k)
#endif

// The polygon whose m corners were just written at corners[n_corners]
static void keep_poly(int m, float ymin, float ymax, float depth, color c, int layer) {
  Poly* p = &polys[n_polys];
  p->first = (uint16_t)n_corners;
  n_corners += m;
  p->ymin = (int16_t)floorf(ymin), p->ymax = (int16_t)ceilf(ymax);
  p->n = (uint8_t)m;
  p->sort = sort_key(layer, part_key != NO_KEY ? part_key : depth, depth);
  p->layer = (uint8_t)layer;
  p->dither = poly_dither;
  p->c = mix(c, C_FOG, (depth - FOG_START) / (FAR_Z - FOG_START));
  n_polys++;
}

static bool no_room(int layer) {
  int room = layer == 3 ? 0 : 160;  // the last 160 polygons, and their corners, are kept for the cars
  if (n_polys < MAX_POLYS - room && n_corners + MAX_V + 4 <= MAX_CORNERS - room * MAX_V) return false;
  dropped++;
  return true;
}
static void emit_any(const v3* pts, int n, color c, int layer);
// Most polygons: a quad wholly ahead and near the screen. Its corners come in registers and are worked out in
// registers: on the calculator a read of RAM (the stack included) takes ~14 cycles. The same sums as emit_any's,
// so the same corners; anything else goes on to it.
static void emit4(v3 p0, v3 p1, v3 p2, v3 p3, color c, int layer) {
#ifdef PROFILE
  if (prof_mode == 1) return;
#endif
  if (no_room(layer)) return;
  {
    const v3 pts[4] = {p0, p1, p2, p3};
    float x[4], y[4], z[4], depth = 0;
    bool ahead = true;
#pragma GCC unroll 4
    for (int i = 0; i < 4; i++) {
      v3 d = vsub(pts[i], cam_pos);
      x[i] = vdot(d, cam_r), y[i] = vdot(d, cam_u), z[i] = vdot(d, cam_f);
      depth += z[i];
      ahead &= z[i] >= NEAR_Z;
    }
    if (ahead) {
      float sx[4], sy[4], xmin = 1e9f, xmax = -1e9f, ymin = 1e9f, ymax = -1e9f;
#pragma GCC unroll 4
      for (int i = 0; i < 4; i++) {
        float k = FOCAL / z[i];
        sx[i] = W / 2 + x[i] * k, sy[i] = VIEW_CY - y[i] * k;
        xmin = fminf(xmin, sx[i]), xmax = fmaxf(xmax, sx[i]), ymin = fminf(ymin, sy[i]), ymax = fmaxf(ymax, sy[i]);
      }
      if (ymax < HUD_PX || ymin > H || xmax < 0 || xmin > W) return;
#ifdef PROFILE
      if (prof_mode == 2) return;
#endif
      if (!(xmin < -GUARD || xmax > W + GUARD || ymin < -GUARD || ymax > H + GUARD)) {
#pragma GCC unroll 4
        for (int i = 0; i < 4; i++) corners[n_corners + i] = (Corner){(CORNER_INT)rintf(sx[i] * 16), (CORNER_INT)rintf(sy[i] * 16)};
        keep_poly(4, ymin, ymax, depth / 4, c, layer);
        return;
      }
    }
  }
  const v3 q[4] = {p0, p1, p2, p3};
  emit_any(q, 4, c, layer);
}
static void emit(const v3* pts, int n, color c, int layer) {
  if (n == 4) { emit4(pts[0], pts[1], pts[2], pts[3], c, layer); return; }
#ifdef PROFILE
  if (prof_mode == 1) return;
#endif
  if (!no_room(layer)) emit_any(pts, n, c, layer);
}
static void emit_any(const v3* pts, int n, color c, int layer) {
  v3 cs[MAX_V], out[MAX_V];
  float depth = 0;
  for (int i = 0; i < n; i++) {
    v3 d = vsub(pts[i], cam_pos);
    cs[i] = (v3){vdot(d, cam_r), vdot(d, cam_u), vdot(d, cam_f)};
    depth += cs[i].z;
  }
  depth /= n;
  int m = 0;
  for (int i = 0; i < n; i++) {
    v3 a = cs[i], b = cs[i + 1 < n ? i + 1 : 0];
    bool ain = a.z >= NEAR_Z, bin = b.z >= NEAR_Z;
    if (ain && m < MAX_V) out[m++] = a;
    if (ain != bin && m < MAX_V) {
      float t = (NEAR_Z - a.z) / (b.z - a.z);
      out[m++] = (v3){a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, NEAR_Z};
    }
  }
  if (m < 3) return;
  float sx[MAX_V + 4], sy[MAX_V + 4], xmin = 1e9f, xmax = -1e9f, ymin = 1e9f, ymax = -1e9f;
  for (int i = 0; i < m; i++) {
    float k = FOCAL / out[i].z;
    sx[i] = W / 2 + out[i].x * k, sy[i] = VIEW_CY - out[i].y * k;
    xmin = fminf(xmin, sx[i]), xmax = fmaxf(xmax, sx[i]), ymin = fminf(ymin, sy[i]), ymax = fmaxf(ymax, sy[i]);
  }
  if (ymax < HUD_PX || ymin > H || xmax < 0 || xmin > W) return;
#ifdef PROFILE
  if (prof_mode == 2) return;
#endif
  if (xmin < -GUARD || xmax > W + GUARD || ymin < -GUARD || ymax > H + GUARD) {  // rare: right by the camera
    m = clip_screen(sx, sy, m, 0, -1, GUARD), m = clip_screen(sx, sy, m, 0, 1, W + GUARD);
    m = clip_screen(sx, sy, m, 1, -1, GUARD), m = clip_screen(sx, sy, m, 1, 1, H + GUARD);
    if (m < 3) return;
    ymin = 1e9f, ymax = -1e9f;
    for (int i = 0; i < m; i++) ymin = fminf(ymin, sy[i]), ymax = fmaxf(ymax, sy[i]);
  }
  for (int i = 0; i < m; i++) corners[n_corners + i] = (Corner){(CORNER_INT)rintf(sx[i] * 16), (CORNER_INT)rintf(sy[i] * 16)};  // rintf: one instruction on the calculator, lrintf a call
  keep_poly(m, ymin, ymax, depth, c, layer);
}

// Could something reaching `margin` from (x, z) be on screen: ahead, within the draw distance and between the
// view's left and right edges (looked at from above, so hills don't matter)
#define VIEW_TAN (W / 2 / FOCAL)  // the view's half width at distance 1
static bool visible_point(float x, float z, float margin) {
  float dx = x - cam_pos.x, dz = z - cam_pos.z;
  float fz = dx * cam_flat.x + dz * cam_flat.z, side = dx * cam_flat.z - dz * cam_flat.x;
  return fz > -margin && fz < FAR_Z + margin && fabsf(side) < fz * VIEW_TAN + margin * 1.25f;  // 1.25: sqrt(1 + VIEW_TAN^2)
}

// Face of a convex solid: wound to point away from the solid's centre, culled if facing away, lit.
static void emit_face(v3* pts, int n, color c, int layer, v3 centre) {
  v3 nrm = vcross(vsub(pts[1], pts[0]), vsub(pts[2], pts[0]));
  v3 fc = {0, 0, 0};
  float inv = 1.0f / n;
  for (int i = 0; i < n; i++) { fc.x += pts[i].x; fc.y += pts[i].y; fc.z += pts[i].z; }
  fc = (v3){fc.x * inv, fc.y * inv, fc.z * inv};
  bool flip = vdot(nrm, vsub(fc, centre)) < 0;
  if (flip) nrm = (v3){-nrm.x, -nrm.y, -nrm.z};
  if (vdot(nrm, vsub(cam_pos, fc)) <= 0) return;  // facing away: culled before any more work
  if (flip)
    for (int i = 0; i < n / 2; i++) { v3 t = pts[i]; pts[i] = pts[n - 1 - i]; pts[n - 1 - i] = t; }
  emit(pts, n, shade(c, 0.5f + 0.5f * fmaxf(0, vdot(vnorm(nrm), LIGHT))), layer);
}

// emit_face for a quad, its corners in registers (reads of RAM, the stack's included, are slow on the calculator)
static inline __attribute__((always_inline)) void emit_face4(v3 a, v3 b, v3 c3, v3 d, color c, int layer, v3 centre) {
  v3 nrm = vcross(vsub(b, a), vsub(c3, a));
  v3 fc = {((a.x + b.x) + c3.x) + d.x, ((a.y + b.y) + c3.y) + d.y, ((a.z + b.z) + c3.z) + d.z};
  fc = (v3){fc.x * 0.25f, fc.y * 0.25f, fc.z * 0.25f};
  bool flip = vdot(nrm, vsub(fc, centre)) < 0;
  if (flip) nrm = (v3){-nrm.x, -nrm.y, -nrm.z};
  if (vdot(nrm, vsub(cam_pos, fc)) <= 0) return;  // facing away: culled before any more work
  color sc = shade(c, 0.5f + 0.5f * fmaxf(0, vdot(vnorm(nrm), LIGHT)));
  if (flip) emit4(d, c3, b, a, sc, layer);
  else emit4(a, b, c3, d, sc, layer);
}

// Hexahedron from 8 corners indexed by bits (1 = +x, 2 = +y, 4 = +z); faces may be any convex quads.
// faces: bit k draws face k (0 -z end, 1 +z end, 2 bottom, 3 top, 4 -x side, 5 +x side)
#define ALL_FACES 0x3F
static void emit_hexa(const v3* v, color c, int layer, int faces) {
  static const uint8_t f[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4},
                                  {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
  v3 centre = {0, 0, 0};
  for (int i = 0; i < 8; i++) { centre.x += v[i].x * 0.125f; centre.y += v[i].y * 0.125f; centre.z += v[i].z * 0.125f; }
  for (int k = 0; k < 6; k++) {
    if (!(faces >> k & 1)) continue;
    emit_face4(v[f[k][0]], v[f[k][1]], v[f[k][2]], v[f[k][3]], c, layer, centre);
  }
}

// Upright box centred on (cx, cz): half sizes hu along the unit direction (ux, uz) and hv across it
static void emit_box(float cx, float cz, float ux, float uz, float hu, float hv, float y0, float y1, color c, int layer) {
  v3 v[8];
  for (int k = 0; k < 8; k++) {
    float a = k & 4 ? hu : -hu, b = k & 1 ? hv : -hv;
    v[k] = (v3){cx + ux * a - uz * b, k & 2 ? y1 : y0, cz + uz * a + ux * b};
  }
  emit_hexa(v, c, layer, ALL_FACES);
}

// Car space (x right, y up, z forward) to world
static float steer_x, steer_z, steer_a;  // while steer_a is set, car_pt turns points about (steer_x, steer_z)
// The body's pose on its springs, set for each frame's car (and level for the ghost): sin and cos of pitch and roll,
// and its rise. While in_wheel is set a wheel is being drawn, wheel_lift off the road.
static float pose_sp, pose_cp = 1, pose_sr, pose_cr = 1, pose_dy, wheel_lift;
static bool in_wheel;
static v3 car_pt(float lx, float ly, float lz) {
  static float h_at = NAN, h_s, h_c, st_at = NAN, st_s, st_c;  // sines kept while the angle is unchanged
  if (steer_a != 0) {
    if (steer_a != st_at) st_at = steer_a, st_s = sinf(steer_a), st_c = cosf(steer_a);
    float dx = lx - steer_x, dz = lz - steer_z, cs = st_c, sn = st_s;
    lx = steer_x + dx * cs + dz * sn, lz = steer_z - dx * sn + dz * cs;
  }
  if (in_wheel) ly += wheel_lift;  // a wheel: on the road (or a kerb), under the springs
  else {  // the body, posed on its springs: pitched and rolled about SUSP_PIVOT, then raised or lowered
    float y = ly - SUSP_PIVOT, z0 = lz;
    lz = z0 * pose_cp - y * pose_sp, y = z0 * pose_sp + y * pose_cp;  // pitch, nose up
    float x0 = lx;
    lx = x0 * pose_cr - y * pose_sr, y = x0 * pose_sr + y * pose_cr;  // roll, right side up
    ly = y + SUSP_PIVOT + pose_dy;
  }
  float tx = car.gx, tz = car.gz;
  if (car.air) {  // in the air the whole car, wheels and all, is turned to its own pitch (too steep to shear)
    static float p_at = NAN, p_s, p_c;
    if (car.air_pitch != p_at) p_at = car.air_pitch, p_s = sinf(p_at), p_c = cosf(p_at);
    float z0 = lz;
    lz = z0 * p_c - ly * p_s, ly = z0 * p_s + ly * p_c, tx = tz = 0;
  }
  if (car.heading != h_at) h_at = car.heading, h_s = sinf(h_at), h_c = cosf(h_at);
  float s = h_s, co = h_c;
  float dx = lx * co + lz * s, dz = -lx * s + lz * co;
  return (v3){car.x + dx, car.y + ly + tx * dx + tz * dz, car.z + dz};  // on the road, tilted with it
}

// Box in car space with the top face's front edge lowered by `nose` and inset by `taper` (a wedge or a cabin)
static void emit_car_block(float x0, float x1, float y0, float y1, float z0, float z1, float nose,
                           float taper_x, float taper_zf, float taper_zr, color c, int layer) {
  v3 v[8];
  for (int i = 0; i < 8; i++) {
    bool top = i & 2, front = i & 4;
    float lx = i & 1 ? x1 - (top ? taper_x : 0) : x0 + (top ? taper_x : 0);
    float lz = front ? z1 - (top ? taper_zf : 0) : z0 + (top ? taper_zr : 0);
    float ly = top ? y1 - (front ? nose : 0) : y0;
    v[i] = car_pt(lx, ly, lz);
  }
  emit_hexa(v, c, layer, ALL_FACES);
}

static float cam_depth(v3 p) { return vdot(vsub(p, cam_pos), cam_f); }

static void emit_wheel(float cx, float cz, float r, float w, float steer);

// Rod: a square bar of thickness t from a to b in car space, without end caps (suspension arms, halo)
// hub: b is on a wheel's upright, so that end follows the wheel (lift) and not the body on its springs.
static void emit_rod(const float* a, const float* b, float t, color c, bool hub, float lift) {
  float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
  d[0] /= l, d[1] /= l, d[2] /= l;
  float up[3] = {0, 1, 0};
  if (fabsf(d[1]) > 0.9f) up[0] = 1, up[1] = 0;
  float sv[3] = {up[1] * d[2] - up[2] * d[1], up[2] * d[0] - up[0] * d[2], up[0] * d[1] - up[1] * d[0]};
  float sl = sqrtf(sv[0] * sv[0] + sv[1] * sv[1] + sv[2] * sv[2]);
  sv[0] /= sl, sv[1] /= sl, sv[2] /= sl;
  float uv[3] = {d[1] * sv[2] - d[2] * sv[1], d[2] * sv[0] - d[0] * sv[2], d[0] * sv[1] - d[1] * sv[0]};
  v3 v[8];
  for (int k = 0; k < 8; k++) {
    const float* o = k & 4 ? b : a;
    float ss = (k & 1 ? t : -t) / 2, uu = (k & 2 ? t : -t) / 2;
    in_wheel = hub && k & 4, wheel_lift = lift;
    v[k] = car_pt(o[0] + sv[0] * ss + uv[0] * uu, o[1] + sv[1] * ss + uv[1] * uu, o[2] + sv[2] * ss + uv[2] * uu);
  }
  in_wheel = false;
  emit_hexa(v, c, 3, 0x3C);  // sides only
}

// The car (designs/cars.html, "B2"). Block: x0 x1 y0 y1 z0 z1 nose taper_x taper_zf taper_zr.
// Rod: ax ay az bx by bz thickness. key: parts on the body share its sort key, less key/1000 (so they sit on
// it); BY_ITSELF sorts by the part's own centre. mirror: drawn again at -x.
enum { BLOCK, ROD, ARM };  // ARM: a rod whose outer end is on an upright
enum { PAINT, CARBON, TRIM };
#define BY_ITSELF -1
#define STEERS -2  // sorts by itself and turns with the front wheels; unsprung, like HUB
#define HUB -3     // sorts by itself and moves with its wheel, not the body
typedef struct { uint8_t kind, col, mirror; int8_t key; float v[10]; } Part;
static const Part CAR_PARTS[] = {
    {BLOCK, CARBON, 0, 0, {-0.85f, 0.85f, 0.2f, 0.26f, -1.3f, 1.2f}},                          // floor plank
    {BLOCK, PAINT, 0, 0, {-0.26f, 0.26f, 0.28f, 0.6f, 1.0f, 3.05f, 0.16f, 0.07f, 0.25f, 0}},    // nose
    {BLOCK, PAINT, 0, 0, {-0.44f, 0.44f, 0.24f, 0.76f, -0.7f, 1.15f, 0, 0.1f, 0.4f, 0}},        // tub
    {BLOCK, PAINT, 1, 0, {0.44f, 0.8f, 0.26f, 0.62f, -1.1f, 0.55f, 0.12f, 0.08f, 0.3f, 0.5f}}, // sidepods
    {BLOCK, PAINT, 0, 10, {-0.24f, 0.24f, 0.6f, 1.06f, -1.9f, -0.55f, 0, 0.07f, 0, 0.7f}},     // engine cover
    {BLOCK, CARBON, 0, 0, {-0.22f, 0.22f, 0.26f, 0.56f, -2.45f, -1.3f}},                       // gearbox
    {BLOCK, TRIM, 0, 15, {-0.025f, 0.025f, 0.7f, 1.12f, -2.25f, -1.3f, 0, 0, 0.5f, 0}},        // fin
    {ROD, CARBON, 1, BY_ITSELF, {0.13f, 0.3f, 2.65f, 0.13f, 0.12f, 2.75f, 0.06f}},             // front wing pylons
    {BLOCK, CARBON, 0, BY_ITSELF, {-1.35f, 1.35f, 0.07f, 0.12f, 2.55f, 3.1f}},                 // front wing
    {BLOCK, TRIM, 1, BY_ITSELF, {0.3f, 1.35f, 0.15f, 0.21f, 2.5f, 2.72f}},                     // its upper flaps
    {BLOCK, PAINT, 1, BY_ITSELF, {1.3f, 1.37f, 0.07f, 0.36f, 2.5f, 3.15f}},                    // its endplates
    {ROD, CARBON, 0, BY_ITSELF, {0, 0.55f, -2.35f, 0, 1.0f, -2.55f, 0.08f}},                   // rear wing pillar
    {BLOCK, PAINT, 0, BY_ITSELF, {-0.95f, 0.95f, 1.19f, 1.26f, -2.68f, -2.45f}},               // rear wing (wing_element)
    {BLOCK, CARBON, 1, BY_ITSELF, {0.95f, 1.01f, 0.55f, 1.44f, -2.98f, -2.25f}},               // its endplates
    {BLOCK, CARBON, 1, STEERS, {0.73f, 0.83f, 0.28f, 0.82f, 1.92f, 2.08f}},                     // front uprights
    {ARM, CARBON, 1, BY_ITSELF, {0.2f, 0.5f, 1.65f, 0.78f, 0.54f, 2.0f, 0.06f}},               // front upper V: all arms meet at the hub's centre
    {ARM, CARBON, 1, BY_ITSELF, {0.2f, 0.5f, 2.35f, 0.78f, 0.54f, 2.0f, 0.06f}},
    {ARM, CARBON, 1, BY_ITSELF, {0.24f, 0.3f, 1.6f, 0.78f, 0.54f, 2.0f, 0.06f}},               // front lower V
    {ARM, CARBON, 1, BY_ITSELF, {0.24f, 0.3f, 2.4f, 0.78f, 0.54f, 2.0f, 0.06f}},
    {BLOCK, CARBON, 1, HUB, {0.7f, 0.8f, 0.28f, 0.82f, -1.78f, -1.62f}},                      // rear uprights
    {ARM, CARBON, 1, BY_ITSELF, {0.2f, 0.52f, -1.4f, 0.75f, 0.54f, -1.7f, 0.06f}},             // rear upper V
    {ARM, CARBON, 1, BY_ITSELF, {0.2f, 0.52f, -2.0f, 0.75f, 0.54f, -1.7f, 0.06f}},
    {ARM, CARBON, 1, BY_ITSELF, {0.2f, 0.3f, -1.35f, 0.75f, 0.54f, -1.7f, 0.06f}},             // rear lower V
    {ARM, CARBON, 1, BY_ITSELF, {0.2f, 0.3f, -2.05f, 0.75f, 0.54f, -1.7f, 0.06f}},
};

// One element of the rear wing, from its leading edge (lz, ly) back along `chord` at angle a up from straight back,
// curving up (cambered) over n pieces; its trailing edge goes to t. Sorted by itself, as the car's other loose parts.
static void wing_element(float x0, float x1, float lz, float ly, float a, float chord, int n, color c, float* t) {
  for (int k = 0; k < n; k++) {
    float b = a + 0.12f * (k - (n - 1) * 0.5f), cb = cosf(b), sb = sinf(b);
    float tz = lz - chord / n * cb, ty = ly + chord / n * sb;  // this piece's back edge
    v3 q[8];
    for (int i = 0; i < 8; i++) {
      float z = i & 4 ? lz : tz, y = i & 4 ? ly : ty, th = i & 2 ? 0.035f : 0;  // thickness, along its upper normal
      q[i] = car_pt(i & 1 ? x1 : x0, y + th * cb, z + th * sb);
    }
    part_key = cam_depth(car_pt(0, (ly + ty) / 2, (lz + tz) / 2));
    emit_hexa(q, c, 3, ALL_FACES);
    lz = tz, ly = ty;
  }
  t[0] = lz, t[1] = ly;
}

// "APEX" across the back of the top flap (its underside, as steep as it stands, faces the chase camera), from (lz, ly) at its leading edge to (tz, ty) at its trailing edge,
// read from behind: a 3x5 dot font, the top row at the trailing edge
static void wing_text(float lz, float ly, float tz, float ty) {
  static const uint16_t font[4] = {0x2BED, 0x6BA4, 0x79A7, 0x5AAD};  // A P E X: 15 bits, row by row from the top
  v3 c0 = car_pt(0, ly, lz);
  if (sinf(car.heading) * (cam_pos.x - c0.x) + cosf(car.heading) * (cam_pos.z - c0.z) > 0) return;  // seen from in front
  float nz = (ty - ly), ny = -(tz - lz), nl = sqrtf(nz * nz + ny * ny);  // just off the underside (the flap is steep)
  nz = -nz / nl * 0.006f, ny = -ny / nl * 0.006f;
  part_key = cam_depth(car_pt(0, ty, tz)) - 0.05f;  // in front of the flap's nearest piece (the sort keeps 1/64)  // in front of the flap's nearest piece (the sort keeps 1/64)
  for (int ch = 0; ch < 4; ch++)
    for (int r = 0; r < 5; r++)
      for (int col = 0; col < 3; col++) {
        if (!(font[ch] >> (14 - r * 3 - col) & 1)) continue;
        float x = (7.5f - ch * 4 - col) * 0.06f, u0 = 0.95f - r * 0.18f, u1 = u0 - 0.18f;  // the flap's whole depth: a dot under a pixel is lost  // from behind, +x is on the left
        float z0 = lz + (tz - lz) * u0 + nz, y0 = ly + (ty - ly) * u0 + ny, z1 = lz + (tz - lz) * u1 + nz, y1 = ly + (ty - ly) * u1 + ny;
        v3 q[4] = {car_pt(-x, y0, z0), car_pt(-x - 0.06f, y0, z0), car_pt(-x - 0.06f, y1, z1), car_pt(-x, y1, z1)};
        emit(q, 4, C_CABIN, 3);
      }
}

static void emit_car(void) {
  float pitch = car.kpitch - car.pitch * PITCH_VIS, roll = car.roll + car.kroll;  // load moved forward dips the nose
  pose_sp = sinf(pitch), pose_cp = cosf(pitch), pose_sr = sinf(roll), pose_cr = cosf(roll);
  // droop and bump stops: the body rises (over a crest, or bouncing back) at most DROOP and sinks at most SINK,
  // easing into each
  float rise = -car.heave * HEAVE_VIS;
  float droop = DROOP * (1 + DROOP_AIR * car.droop);
  pose_dy = car.ride + (rise > 0 ? droop * tanhf(rise / droop) : SINK * tanhf(rise / SINK));
  emit_wheel(-WX, WF, WR_F, WW_F, car.delta);
  emit_wheel(WX, WF, WR_F, WW_F, car.delta);
  emit_wheel(-WX, WR, WR_R, WW_R, 0);
  emit_wheel(WX, WR, WR_R, WW_R, 0);
  float body = cam_depth(car_pt(0, 0.5f, 0));
  for (unsigned i = 0; i < sizeof CAR_PARTS / sizeof *CAR_PARTS; i++) {
    const Part* p = &CAR_PARTS[i];
    color c = p->col == PAINT ? C_CAR : p->col == CARBON ? C_CABIN : C_TRIM;
    for (int side = 1; side >= (p->mirror ? -1 : 1); side -= 2) {
      const float* v = p->v;
      float lift = car.kerb[(side > 0) + ((p->kind == BLOCK ? v[4] : v[5]) < 0 ? 2 : 0)];  // its wheel's
      if (p->kind == BLOCK && p->v[2] == 1.19f) {  // the rear wing: main plane, middle flap, and the top flap that turns
        float t[2];
        wing_element(v[0], v[1], -2.33f, 0.98f, 0.14f, 0.34f, 3, C_CABIN, t);  // main plane, curving up into...
        wing_element(v[0], v[1], t[0] + 0.04f, t[1] + 0.03f, 0.45f, 0.22f, 2, C_CABIN, t);  // ...the middle flap, into...
        float a = FLAP_SHUT + (FLAP_OPEN - FLAP_SHUT) * car.drs_open, r = FLAP_PIVOT * FLAP_CHORD;
        float pz = t[0] + 0.04f - r * cosf(FLAP_SHUT), py = t[1] + 0.03f + r * sinf(FLAP_SHUT);  // the axle
        float lz = pz + r * cosf(a), ly = py - r * sinf(a);  // the leading edge, turned about it
        wing_element(v[0], v[1], lz, ly, a, FLAP_CHORD, 2, C_FLAP, t);  // ...the top flap
        if (car.drs_open < 0.3f) wing_text(lz, ly, t[0], t[1]);
      } else if (p->kind == BLOCK) {
        float x0 = side > 0 ? v[0] : -v[1], x1 = side > 0 ? v[1] : -v[0];
        part_key = p->key < 0 ? cam_depth(car_pt((x0 + x1) / 2, (v[2] + v[3]) / 2, (v[4] + v[5]) / 2))
                              : body - p->key * 0.001f;
        if (p->key == STEERS) steer_x = WX * side, steer_z = WF, steer_a = car.delta;
        in_wheel = p->key == STEERS || p->key == HUB, wheel_lift = lift;
        emit_car_block(x0, x1, v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], c, 3);
        steer_a = 0, in_wheel = false;
      } else {
        float a[3] = {v[0] * side, v[1], v[2]}, b[3] = {v[3] * side, v[4], v[5]};
        part_key = p->key == BY_ITSELF ? cam_depth(car_pt((a[0] + b[0]) / 2, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2))
                                       : body - p->key * 0.001f;
        emit_rod(a, b, v[6], c, p->kind == ARM, lift);
      }
    }
  }
  // rear light, flat on the back of the crash structure: red braking, blue on the throttle, dark coasting.
  // Unshaded, and only from behind.
  v3 q[4] = {car_pt(-0.2f, 0.28f, -2.46f), car_pt(0.2f, 0.28f, -2.46f), car_pt(0.2f, 0.52f, -2.46f), car_pt(-0.2f, 0.52f, -2.46f)};
  if (sinf(car.heading) * (cam_pos.x - q[0].x) + cosf(car.heading) * (cam_pos.z - q[0].z) < 0) {
    part_key = cam_depth(q[0]);
    emit(q, 4, car.pedal < 0 ? C_LIGHT_STOP : car.pedal > 0 ? C_LIGHT_GO : C_LIGHT_OFF, 3);
  }
  part_key = NO_KEY;
  pose_sp = pose_sr = pose_dy = 0, pose_cp = pose_cr = 1;  // level again, for the ghost
}

// Wheel: a 12-sided prism (round enough from behind and low down), axis across the car; front wheels turn with
// the steering, all of them spin. Its ends are drawn as two 7-cornered halves, to stay within MAX_V.
#define WHEEL_N 12
static void emit_wheel(float cx, float cz, float r, float w, float steer) {
  const float cy = r;
  wheel_lift = car.kerb[(cx > 0) + (cz < 0 ? 2 : 0)], in_wheel = true;
  float x_in = cx > 0 ? cx - w / 2 : cx + w / 2, x_out = cx > 0 ? cx + w / 2 : cx - w / 2;
  v3 rim_in[WHEEL_N + 1], rim_out[WHEEL_N + 1];
  float cs = cosf(steer), sn = sinf(steer);
  float ws = sinf(car.wheel_turn), wc = cosf(car.wheel_turn);
  for (int k = 0; k < WHEEL_N; k++) {
    // sin and cos of wheel_turn + k steps: the two sums, from a table of the steps
    static const float ks[WHEEL_N] = {0, 0.5f, 0.8660254f, 1, 0.8660254f, 0.5f, 0, -0.5f, -0.8660254f, -1, -0.8660254f, -0.5f};
    float sk = ks[k], ck = ks[(k + 3) % WHEEL_N];
    float dy = r * (ws * ck + wc * sk), dz = r * (wc * ck - ws * sk);
    for (int o = 0; o < 2; o++) {
      float dx = (o ? x_out : x_in) - cx;
      float rx = dx * cs + dz * sn, rz = -dx * sn + dz * cs;  // turn about the wheel's vertical axis
      (o ? rim_out : rim_in)[k] = car_pt(cx + rx, cy + dy, cz + rz);
    }
  }
  v3 centre = car_pt(cx, cy, cz);
  part_key = cam_depth(car_pt(cx > 0 ? cx + 0.2f : cx - 0.2f, cy, cz));  // its outer face: wheels sit outside the body
  for (int k = 0; k < WHEEL_N; k++) {
    int j = (k + 1) % WHEEL_N;
    v3 q[4] = {rim_in[k], rim_in[j], rim_out[j], rim_out[k]};
    emit_face(q, 4, C_TYRE, 3, centre);
  }
  rim_in[WHEEL_N] = rim_in[0], rim_out[WHEEL_N] = rim_out[0];
  for (int half = 0; half < 2; half++) {  // emit_face may reverse the corners it's given: copies
    v3 a[WHEEL_N / 2 + 1], b[WHEEL_N / 2 + 1];
    memcpy(a, rim_out + half * WHEEL_N / 2, sizeof a), memcpy(b, rim_in + half * WHEEL_N / 2, sizeof b);
    emit_face(a, WHEEL_N / 2 + 1, C_HUB, 3, centre);
    emit_face(b, WHEEL_N / 2 + 1, C_TYRE, 3, centre);
  }
  part_key = NO_KEY;
  in_wheel = false;
}

// The ghost at race_clock: the car's own shape, simplified (wheels as two axle blocks), drawn see-through.
// Hidden before there's a best run and once its run is over.
static void emit_ghost(void) {
  float f = race_clock * GHOST_HZ;
  int i = (int)f;
  if (ghost_n < 2 || i >= ghost_n - 1) return;
  f -= i;
  const Sample *a = &ghost[i], *b = &ghost[i + 1];
  float gx = (a->x + (b->x - a->x) * f) / 8, gz = (a->z + (b->z - a->z) * f) / 8, gy = (a->y + (b->y - a->y) * f) / 100;
  float ha = a->h / 10000.0f, gh = ha + wrap_angle(b->h / 10000.0f - ha) * f;
  if (!visible_point(gx, gz, 4)) return;
  // tilt it with the road: the slope of the nearest stretch, found from the start (the ghost is cheap to place)
  static int near = 0;
  if (race_clock < 0.2f) near = 4;
  near = nearest_point(gx, gz, near);
  int s0 = near > 0 ? near - 1 : 0, s1 = s0 + 1 < n_pts ? s0 + 1 : s0;
  float sx = px[s1] - px[s0], sz = pz[s1] - pz[s0], l2 = sx * sx + sz * sz + 1e-6f, along = (ry[s1] - ry[s0]) / l2;
  Car saved = car;
  car.x = gx, car.z = gz, car.y = gy, car.heading = gh, car.gx = sx * along, car.gz = sz * along;
  car.air = a->p != GROUNDED && b->p != GROUNDED, car.air_pitch = car.air ? (a->p + (b->p - a->p) * f) / 10000 : 0;
  poly_dither = true;
  part_key = cam_depth(car_pt(0, 0.5f, 0));
  emit_car_block(-0.5f, 0.5f, 0.24f, 0.76f, -2.45f, 3.05f, 0.3f, 0.1f, 0.4f, 0, C_GHOST, 3);            // body
  emit_car_block(-1.33f, 1.33f, 0.0f, 1.08f, 1.46f, 2.54f, 0, 0, 0, 0, C_GHOST_DARK, 3);                    // front wheels
  emit_car_block(-1.4f, 1.4f, 0.0f, 1.08f, -2.24f, -1.16f, 0, 0, 0, 0, C_GHOST_DARK, 3);                // rear wheels
  part_key -= 0.01f;
  emit_car_block(-0.3f, 0.3f, 0.6f, 1.06f, -1.9f, 0.2f, 0, 0.07f, 0.3f, 0.7f, C_GHOST_DARK, 3);         // cockpit and engine cover
  emit_car_block(-0.95f, 0.95f, 1.08f, 1.26f, -2.8f, -2.35f, 0, 0, 0, 0, C_GHOST, 3);                    // rear wing
  part_key = NO_KEY;
  poly_dither = false;
  car = saved;
}

typedef struct { float x, z, nx, nz, y, w; } Stretch;  // a track point: road_pt's inputs
static inline __attribute__((always_inline)) v3 rp(const Stretch* p, float off, float up) { return (v3){p->x + p->nx * off, p->y + up, p->z + p->nz * off}; }
static void build_scene(void) {
  n_polys = n_corners = 0;
  // end walls
  part_key = NO_KEY;
  for (int e = 0; e < 2; e++) {
    int i = e ? n_pts - 1 : 0;
    if (!visible_point(px[i], pz[i], hw[i] + 2)) continue;  // spans the road
    part_key = cam_depth((v3){px[i], ry[i], pz[i]}) - 1.6f;  // after the last stretch's road
    float tx = -nz[i] * (e ? 1 : -1), tz = nx[i] * (e ? 1 : -1);  // out of the road
    emit_box(px[i] + tx * WALL_T / 2, pz[i] + tz * WALL_T / 2, nx[i], nz[i], hw[i] + WALL_T, WALL_T / 2, fminf(0, ry[i]), ry[i] + WALL_H, C_WALL_A, 2);
  }
  // start line, checkpoint arches (dimmed once passed) and the finish arch over a chequered line
  for (int k = -1; k <= N_CPS; k++) {
    int i = k < 0 ? 6 : gate_idx[k];
    if (!visible_point(px[i], pz[i], hw[i] + 2)) continue;  // spans the road
    part_key = cam_depth((v3){px[i], ry[i], pz[i]}) - 1.6f;  // after the road it stands on
    float w = hw[i], tx = -nz[i], tz = nx[i];  // along the road
    bool line = k < 0 || k == N_CPS;
    if (line)
      for (int c = 0; c < 8; c++) {
        float a = -w + 2 * w * c / 8, b = -w + 2 * w * (c + 1) / 8;
        for (int r = 0; r < 2; r++) {
          float f0 = r * 1.5f - 1.5f, f1 = f0 + 1.5f;
          v3 q[4] = {road_pt(i, a, 0), road_pt(i, b, 0), road_pt(i, b, 0), road_pt(i, a, 0)};
          for (int v = 0; v < 4; v++) q[v].x += tx * (v == 0 || v == 1 ? f0 : f1), q[v].z += tz * (v == 0 || v == 1 ? f0 : f1);
          emit(q, 4, (c + r) & 1 ? C_LINE_W : C_LINE_B, 1);
        }
      }
    color c = k < 0 ? C_START : k == N_CPS ? C_FINISH : k < car.gates ? C_GATE_DONE : C_GATE;
    for (int sd = -1; sd <= 1; sd += 2)
      emit_box(px[i] + nx[i] * (w + 0.4f) * sd, pz[i] + nz[i] * (w + 0.4f) * sd, nx[i], nz[i], 0.4f, 0.4f,
               fminf(0, ry[i]), road_pt(i, (w + 0.4f) * sd, ARCH_H).y, c, 2);
    float top = fmaxf(road_pt(i, w, ARCH_H).y, road_pt(i, -w, ARCH_H).y);
    emit_box(px[i], pz[i], nx[i], nz[i], w + 0.8f, 0.4f, top - 0.8f, top, c, 2);
  }
  for (int k = 0; k < n_skids; k++) {
    const float* m = skid[k];
    if (!visible_point(m[0], m[1], 2)) continue;
    float dx = m[2] - m[0], dz = m[3] - m[1], l = sqrtf(dx * dx + dz * dz);
    if (l < 0.01f) continue;
    float ox = -dz / l * (WW_R / 2), oz = dx / l * (WW_R / 2);
    part_key = cam_depth((v3){m[0], m[4], m[1]}) - 2.0f;  // after the road under it
    v3 q[4] = {{m[0] + ox, m[4], m[1] + oz}, {m[2] + ox, m[5], m[3] + oz}, {m[2] - ox, m[5], m[3] - oz}, {m[0] - ox, m[4], m[1] - oz}};
    emit(q, 4, C_SKID, 1);
  }
  // The track last of the scenery: if a view ever needs more polygons than there's room for, it's the track
  // that loses some, not the gates or tyre marks
  // Far track is drawn in longer stretches (every 2nd point past 150 units, 4th past 300): the same road at
  // a quarter of the polygons, where the stretches are only a few pixels long anyway
  for (int i = 0, j; i + 1 < n_pts; i = j) {
    float d = cam_depth((v3){px[i], ry[i], pz[i]});
    int stride = d > 300 ? 4 : d > 150 ? 2 : 1, band = (i / (stride == 4 ? 4 : 2)) & 1;  // band: alternating colours
    j = (i / stride + 1) * stride;  // on the stride's grid, so the far pieces don't shift as the car moves
    if (j > n_pts - 1) j = n_pts - 1;
    float reach = fmaxf(hw[i], hw[j]) + WALL_T + 1;  // the road's edge and wall, from its centre line
    if (!visible_point(px[i], pz[i], reach) && !visible_point(px[j], pz[j], reach)) continue;
    // this stretch's two ends, read from RAM once (slow on the calculator) and kept in registers
    const Stretch A = {px[i], pz[i], nx[i], nz[i], ry[i], hw[i]}, B = {px[j], pz[j], nx[j], nz[j], ry[j], hw[j]};
    part_key = cam_depth((v3){(A.x + B.x) / 2, (A.y + B.y) / 2, (A.z + B.z) / 2});
    v3 road[4] = {rp(&A, A.w, 0), rp(&B, B.w, 0), rp(&B, -B.w, 0), rp(&A, -A.w, 0)};
    v3 up = vcross(vsub(road[1], road[0]), vsub(road[3], road[0]));
    // the camera is under this stretch (lower than it, and below its surface): its top can't be seen. Not just below
    // its surface: over a crest the steep road ahead is like that, but its top is still seen beyond the crest
    bool under = cam_pos.y < fminf(A.y, B.y) && vdot(up, vsub(cam_pos, road[0])) * up.y < 0;
    if (!under) emit4(road[0], road[1], road[2], road[3], jump_t[j] >= 5 || jump_t[j] == 2 ? (band ? C_LAND_A : C_LAND_B) : jump_t[j] == 4 ? (band ? C_DECK_A : C_DECK_B) : jump_t[j] ? (band ? C_KICK_A : C_KICK_B) : band ? C_ROAD_A : C_ROAD_B, 0);
    // edges: red and white kerbs where the road bends, a white line on the straights
    float bend = fabsf(A.nx * B.nz - A.nz * B.nx) / (j - i);
    for (int sd = -1; sd <= 1; sd += 2) {
      if (under) break;
      bool painted = bend > 0.02f && !(kerb_t[j] & (sd > 0 ? 4 | 16 : 8 | 16));  // red and white paint, not by a raised kerb
      color ec = painted || kerb_t[j] & (sd > 0 ? 1 : 2) ? (band ? C_FINISH : C_LINE_W) : C_LINE_W;
      float ki = painted ? 1.2f : 0.35f;
      if (d < 120 && kerb_t[j] & (sd > 0 ? 1 : 2)) {  // raised (near only): a ramp up from the road, then a flat top
        float ii = (A.w - KERB_W - kerb_x[i]) * sd, ij = (B.w - KERB_W - kerb_x[j]) * sd, ti = (A.w - KERB_W * 0.4f - kerb_x[i]) * sd, tj = (B.w - KERB_W * 0.4f - kerb_x[j]) * sd;
        v3 ramp[4] = {rp(&A, ii, 0), rp(&B, ij, 0), rp(&B, tj, KERB_H), rp(&A, ti, KERB_H)};
        v3 top[4] = {rp(&A, ti, KERB_H), rp(&B, tj, KERB_H), rp(&B, B.w * sd, KERB_H), rp(&A, A.w * sd, KERB_H)};
        emit_face4(ramp[0], ramp[1], ramp[2], ramp[3], ec, 1, rp(&A, (A.w + 1) * sd, -1));
        emit4(top[0], top[1], top[2], top[3], ec, 1);
        continue;
      }
      float kw = kerb_t[j] & (sd > 0 ? 1 : 2) ? KERB_W + kerb_x[j] : ki;  // far raised kerbs: flat, but as wide
      float ai = (A.w - kw) * sd, aj = (B.w - kw) * sd;
      v3 e[4] = {rp(&A, A.w * sd, 0), rp(&B, B.w * sd, 0), rp(&B, aj, 0), rp(&A, ai, 0)};
      emit4(e[0], e[1], e[2], e[3], ec, 1);
    }
    // walls: a solid block each side, alternating panels
    color wc = band ? C_WALL_A : C_WALL_B;
    for (int sd = -1; sd <= 1; sd += 2) {
      v3 v[8];
      for (int k = 0; k < 8; k++) {
        const Stretch* P = k & 4 ? &B : &A;
        float off = P->w * sd;  // the wall sits on the road edge's height
        v[k] = rp(P, off, k & 2 ? WALL_H : 0);
        v[k].x += P->nx * sd * (k & 1 ? WALL_T : 0), v[k].z += P->nz * sd * (k & 1 ? WALL_T : 0);
      }
      emit_hexa(v, wc, 2, 0x38);  // top and sides: its ends meet the next block, its bottom the road
      // raised road: a skirt from the wall's outside down to the ground (a thin deck over other road), seen only from outside
      if (v[1].y > 0.05f || v[5].y > 0.05f) {
        float bi = bridge[i] ? v[1].y - DECK : 0, bj = bridge[j] ? v[5].y - DECK : 0;
        v3 sk[4] = {v[1], v[5], {v[5].x, bj, v[5].z}, {v[1].x, bi, v[1].z}};
        emit_face4(sk[0], sk[1], sk[2], sk[3], bridge[i] || bridge[j] ? C_UNDER : C_WALL_B, 2, rp(&A, 0, 0));
      }
    }
    if (under && (bridge[i] || bridge[j])) {  // a bridge from below: solid, drawn over its own walls
      float wi = A.w + WALL_T, wj = B.w + WALL_T;
      v3 deck[4] = {rp(&A, wi, -DECK), rp(&B, wj, -DECK), rp(&B, -wj, -DECK), rp(&A, -wi, -DECK)};
      part_key -= 0.05f;
      emit4(deck[0], deck[1], deck[2], deck[3], C_UNDER, 2);
    }
  }
  part_key = NO_KEY;
  PROF(PR_TRACK);
  emit_car();
  emit_ghost();
  PROF(PR_CAR);
}

// Sort order[] by sort_key: radix sort, a byte at a time (four passes, so it ends back in order[])
static uint32_t span[MAX_POLYS];  // the sort's scratch space, then each polygon's rows and number, in drawing order
static void sort_polys(void) {
  uint16_t *a = order, *b = (uint16_t*)span;
  for (int i = 0; i < n_polys; i++) order[i] = (uint16_t)i;
  for (int shift = 0; shift < 32; shift += 8) {
    int at[257] = {0};
    for (int i = 0; i < n_polys; i++) at[(polys[a[i]].sort >> shift & 255) + 1]++;
    for (int k = 0; k < 256; k++) at[k + 1] += at[k];
    for (int i = 0; i < n_polys; i++) b[at[polys[a[i]].sort >> shift & 255]++] = a[i];
    uint16_t* t = a;
    a = b, b = t;
  }
}

static color strip[W_MAX * STRIP_H];
static color sky_rows[H_MAX];
#if !PLATFORM_DEVICE
static color* test_frame;  // self-test only: a copy of each rendered frame, to check the renderer apart from the display
#endif

typedef uint32_t __attribute__((may_alias)) pixel_pair;  // two pixels per store
static void fill_span(color* d, int len, color c) {
  if (len <= 0) return;
  if ((uintptr_t)d & 2) *d++ = c, len--;
  pixel_pair cc = c | (uint32_t)c << 16, *d2 = (pixel_pair*)d;
  for (int k = len >> 1; k > 0; k--) *d2++ = cc;
  if (len & 1) d[len - 1] = c;
}

// Rows of this strip the polygon covers, a pixel where its centre is inside: (top, bottom] edges, [left, right).
static void fill_poly(const Poly* p, int y0, int y1) {
  int ya = p->ymin > y0 ? p->ymin : y0, yb = p->ymax < y1 - 1 ? p->ymax : y1 - 1;
  if (ya > yb) return;
  // Nearly every polygon only goes down one side and up the other (one top, one bottom): each row then meets one
  // edge going down and one going up, so each edge's x is just written, never read back to compare (reads of RAM
  // are slow on the calculator). Left and right are the two in either order; the rows come out as below.
  int n = p->n, turns = 0, first = 0, last = 0;
  const Corner* q = &corners[p->first];
  for (int i = 0; i < n; i++) {
    int dy = q[i + 1 < n ? i + 1 : 0].y - q[i].y, sg = (dy > 0) - (dy < 0);
    if (!sg) continue;
    if (!first) first = sg;
    else if (sg != last) turns++;
    last = sg;
  }
  if (first && turns + (last != first) == 2) {
    float xd[STRIP_H], xu[STRIP_H];
    for (int y = ya; y <= yb; y++) xd[y - y0] = 1e9f;
    float ax = q[n - 1].x * (1 / 16.0f), ay = q[n - 1].y * (1 / 16.0f);
    for (int i = 0; i < n; i++) {  // edge from corner i-1 to i
      float bx = q[i].x * (1 / 16.0f), by = q[i].y * (1 / 16.0f);
      if (ay != by) {
        float lo = fminf(ay, by), hi = fmaxf(ay, by), slope = (bx - ax) / (by - ay);
        int ys = (int)ceilf(lo - 0.5f), ye = (int)ceilf(hi - 0.5f) - 1;
        if (ys < ya) ys = ya;
        if (ye > yb) ye = yb;
        float* dst = by > ay ? xd : xu;
        for (int y = ys; y <= ye; y++) dst[y - y0] = ax + (y + 0.5f - ay) * slope;
      }
      ax = bx, ay = by;
    }
    color c = p->c;
    bool dither = p->dither;
    for (int y = ya; y <= yb; y++) {
      float d = xd[y - y0];
      if (d == 1e9f) continue;
      float u = xu[y - y0], l = fminf(d, u), r = fmaxf(d, u);
      int a = (int)ceilf(l - 0.5f), b = (int)ceilf(r - 0.5f);
      if (a < 0) a = 0;
      if (b > W) b = W;
      color* row = &strip[(y - y0) * W];
      if (dither) for (int x = a + ((a + y) & 1); x < b; x += 2) row[x] = c;
      else fill_span(row + a, b - a, c);
    }
    return;
  }
  float cx[MAX_V + 4], cy[MAX_V + 4];
  for (int i = 0; i < p->n; i++) cx[i] = corners[p->first + i].x * (1 / 16.0f), cy[i] = corners[p->first + i].y * (1 / 16.0f);
  float xl[STRIP_H], xr[STRIP_H];
  for (int y = ya; y <= yb; y++) xl[y - y0] = 1e9f, xr[y - y0] = -1e9f;
  for (int i = 0; i < p->n; i++) {  // each edge once: its slope, then the rows it crosses
    int k = i + 1 < p->n ? i + 1 : 0;
    float ay = cy[i], by = cy[k];
    if (ay == by) continue;
    float lo = fminf(ay, by), hi = fmaxf(ay, by), slope = (cx[k] - cx[i]) / (by - ay);
    int ys = (int)ceilf(lo - 0.5f), ye = (int)ceilf(hi - 0.5f) - 1;  // rows with lo <= y + 0.5 < hi
    if (ys < ya) ys = ya;
    if (ye > yb) ye = yb;
    for (int y = ys; y <= ye; y++) {
      float x = cx[i] + (y + 0.5f - ay) * slope;
      if (x < xl[y - y0]) xl[y - y0] = x;
      if (x > xr[y - y0]) xr[y - y0] = x;
    }
  }
  for (int y = ya; y <= yb; y++) {
    if (xl[y - y0] > xr[y - y0]) continue;
    int a = (int)ceilf(xl[y - y0] - 0.5f), b = (int)ceilf(xr[y - y0] - 0.5f);
    if (a < 0) a = 0;
    if (b > W) b = W;
    color* row = &strip[(y - y0) * W];
    if (p->dither) for (int x = a + ((a + y) & 1); x < b; x += 2) row[x] = p->c;
    else fill_span(row + a, b - a, p->c);
  }
}


static void render(void) {
  // Drawn where the car is now, not at the last fixed physics step: frames don't fall on those steps, and
  // 2 steps one frame and 3 the next is a stutter of a third of the car's movement
  float a = car.phys_acc, x = car.x, z = car.z, y = car.y, hd = car.heading;
  car.x += car.vx * a, car.z += car.vz * a, car.y += (car.air ? car.vy : car.gx * car.vx + car.gz * car.vz) * a, car.heading += car.yaw_rate * a;
  setup_camera();
#ifdef PROFILE
  if (prof_mode == 3) {  // a first, untimed pass: the timed one below runs with warm caches
    uint32_t keep[PR_N];
    memcpy(keep, prof_ms, sizeof keep);
    build_scene();
    memcpy(prof_ms, keep, sizeof keep);
    prof_t = eadk_timing_millis();
  }
#endif
  build_scene();
  PROF(PR_SCENE);
  car.x = x, car.z = z, car.y = y, car.heading = hd;
  if (n_polys > max_polys) max_polys = n_polys;
  sort_polys();
  for (int y = HUD_PX; y < H; y++) {
    float d = (y - horizon_y) / VIEW_SCALE;
    sky_rows[y] = d < 0 ? mix(C_FOG, C_SKY_TOP, -d / 110.0f) : mix(C_FOG, C_GRASS, fminf(1, d / 2.0f));  // green ground right up to the horizon
  }
  // Each strip checks every polygon's rows: one read each from here, not three (reads of RAM are slow on the calculator).
  // Rows held in a byte each: on screen they're 0..240, and a polygon is only kept if it reaches below the HUD
  for (int i = 0; i < n_polys; i++) {
    const Poly* p = &polys[order[i]];
    int lo = p->ymin < 0 ? 0 : p->ymin, hi = p->ymax > 255 ? 255 : p->ymax;
    span[i] = (uint32_t)order[i] << 16 | (uint32_t)hi << 8 | (uint32_t)lo;
  }
  PROF(PR_SORT);
  for (int y0 = HUD_PX; y0 < H; y0 += STRIP_H) {
    int y1 = y0 + STRIP_H > H ? H : y0 + STRIP_H;
    for (int y = y0; y < y1; y++) {
      fill_span(&strip[(y - y0) * W], W, sky_rows[y]);
    }
    for (int i = 0; i < n_polys; i++) {
      uint32_t sp = span[i];
      if ((int)(sp >> 8 & 255) >= y0 && (int)(sp & 255) < y1) fill_poly(&polys[sp >> 16], y0, y1);
    }
    PROF(PR_FILL);
    eadk_display_push_rect((eadk_rect_t){0, (uint16_t)y0, W, (uint16_t)(y1 - y0)}, strip);
    PROF(PR_PUSH);
#if !PLATFORM_DEVICE
    if (test_frame) memcpy(&test_frame[y0 * W], strip, sizeof(color) * W * (y1 - y0));
#endif
  }
}

static void format_time(char* s, float t) {
  int cs = (int)(t * 100 + 0.5f);
  sprintf(s, "%d:%02d.%02d", cs / 6000, cs / 100 % 60, cs % 100);
}

static int fps;

// At the finish: the gap to the record it was racing (green ahead, red behind), or the time itself on a
// first run, on a black box mid-screen. Drawn once; the main loop holds it for 2 s, then restarts.
static void draw_result(void) {
  char line[24], a[16];
  int cs = (int)lrintf(fabsf(finish_delta) * 100);  // hundredths, rounded
  if (had_best) sprintf(line, "%s%d.%02d%s", finish_delta < 0 ? "-" : "+", cs / 100, cs % 100, finish_delta < 0 ? "  PR" : "");
  else format_time(a, car.last_time), sprintf(line, "%s  PR", a);
  int w = (int)strlen(line) * 10;  // large font: 10 x 18
  eadk_display_push_rect_uniform((eadk_rect_t){(UI_W - w) / 2 - 12, 52, w + 24, 34}, 0);
  eadk_display_draw_string(line, (eadk_point_t){(UI_W - w) / 2, 60}, true, !had_best || finish_delta < 0 ? C_AHEAD : C_FINISH, 0);
}

// The HUD's texts, as last drawn: each is drawn again only when it changes (the best time and the frame
// rate seldom do). Emptied when something may have drawn over them.
static char hud_shown[5][40];
static void hud_text(int i, const char* s, eadk_point_t at, bool large, color fg) {
  if (strcmp(hud_shown[i], s) == 0) return;
  strcpy(hud_shown[i], s);
  eadk_display_draw_string(s, at, large, fg, C_HUD_BG);
}
static void draw_hud(void) {
  char a[16], line[40];
  if (car.finished) {
    if (!hud_shown[0][0]) eadk_display_push_rect_uniform((eadk_rect_t){0, 0, 186, HUD_H}, C_HUD_BG), hud_shown[3][0] = hud_shown[4][0] = 0;
    format_time(a, car.lap_time);
    sprintf(line, "FINISH %s ", a);
    hud_text(0, line, (eadk_point_t){4, 1}, true, C_HUD_TX);
  }
#ifdef PROFILE
  else if (1) {  // in place of the meters, tenths of a ms a frame: Scene (its Track, its Car) Fill Display-push; N polygons
    if (prof_mode == 4) sprintf(line, "CLOCK %dms (182 = 550MHz)  ", (int)prof_clock); else
    if (prof_mode >= 5) sprintf(line, "MEM%d %dms                 ", prof_mode, (int)prof_mem); else
    sprintf(line, "S%d T%d C%d F%d D%d N%d   ", (int)(prof_shown[1] + prof_shown[6] + prof_shown[7]), (int)prof_shown[6], (int)prof_shown[7], (int)prof_shown[3], (int)prof_shown[4], prof_polys);
    hud_text(3, line, (eadk_point_t){4, 4}, false, C_HUD_TX);
  }
#endif
  else {  // speed and downforce, each 0-100 of what top speed gives
    if (hud_shown[0][0]) eadk_display_push_rect_uniform((eadk_rect_t){0, 0, 186, HUD_H}, C_HUD_BG), hud_shown[0][0] = 0;
    float v = fminf(1, fabsf(car.speed) / TUNE(T_TOP)), m[2] = {v, v * v * (1 - DRS_DF * car.drs_open)};  // DRS sheds some
    for (int i = 0; i < 2; i++) {
      int x = 4 + i * 92, fill = (int)lrintf(m[i] * 100);
      sprintf(line, "%s%3d", i ? "DF " : "SPD", fill);
      hud_text(3 + i, line, (eadk_point_t){x, 4}, false, C_HUD_TX);
      int bx = x + 52, f = fill * 36 / 100;  // the small font is 7 wide: the text takes 49
      eadk_display_push_rect_uniform((eadk_rect_t){bx, 6, f, 8}, C_HUD_ACC);
      eadk_display_push_rect_uniform((eadk_rect_t){bx + f, 6, 36 - f, 8}, rgb(58, 60, 66));
    }
  }
  if (car.best_time > 0) {
    format_time(a, car.best_time);
    sprintf(line, "BEST %s", a);
  } else {
    sprintf(line, car.running ? "            " : "( TO START   ");
  }
  hud_text(1, line, (eadk_point_t){UI_W - 132, 4}, false, C_HUD_ACC);
  sprintf(line, "%2d fps", fps);
  hud_text(2, line, (eadk_point_t){UI_W - 42, 4}, false, C_HUD_TX);
}

// ---- Menu (OK): resume, pick a track, see the controls ----
static void select_track(int t) {
  track = t;
  if (t) sprintf(save_name, "apex%d%s.bin", t + 1, t == 2 ? "d" : t == 3 ? "t" : "");  // Flow, Jumps redrawn: fresh records
  else strcpy(save_name, "apex.bin");
  build_track();
  ghost_n = 0;
  car.best_time = 0;
  load_ghost();
  reset_race();
}

#define MENU_X ((UI_W - MENU_W) / 2)
#define MENU_W 220
#define MENU_ITEMS (N_TRACKS + 3)  // resume, the tracks, traction control, controls
static void draw_menu(int sel, bool controls) {
  int mh = MENU_ITEMS * 30 + 10 > 160 ? MENU_ITEMS * 30 + 10 : 160;
  eadk_display_push_rect_uniform((eadk_rect_t){MENU_X - 2, 38, MENU_W + 4, mh + 4}, C_HUD_ACC);  // a thin frame
  eadk_display_push_rect_uniform((eadk_rect_t){MENU_X, 40, MENU_W, mh}, C_HUD_BG);
  if (controls) {
    // key in red, then what it does: drawn apart, so a two-byte sign (the calculator's font is UTF-8) can't shift the column
#ifdef GHOST_FILE
    static const char* lines[][2] = {{"Up / W", "accelerate"}, {"Down / S", "brake, reverse"}, {"Left / A", "steer left"},
                                     {"Right / D", "steer right"}, {"Space", "handbrake"}, {"R T 5 Ret", "restart"},
                                     {"Tab / M", "this menu"}, {"Esc", "quit"}};
#else
    static const char* lines[][2] = {{"(", "accelerate"}, {"\xC3\x97", "brake, reverse"}, {"6", "steer left"},
                                     {"\xC3\xB7", "steer right"}, {"4", "handbrake"}, {"5 / EXE", "restart"},
                                     {"OK", "this menu"}, {"Back", "quit"}};
#endif
    for (int i = 0; i < 8; i++) {
      eadk_display_draw_string(lines[i][0], (eadk_point_t){MENU_X + 14, 48 + i * 17}, false, C_FINISH, C_HUD_BG);
      eadk_display_draw_string(lines[i][1], (eadk_point_t){MENU_X + 14 + 7 * 11, 48 + i * 17}, false, C_HUD_TX, C_HUD_BG);
    }
    eadk_display_draw_string("any key: back", (eadk_point_t){MENU_X + 14, 184}, false, C_HUD_ACC, C_HUD_BG);
    return;
  }
  for (int i = 0; i < MENU_ITEMS; i++) {
    char line[24], a[16] = "-";
    if (i == 0) strcpy(line, " Resume");
    else if (i == MENU_ITEMS - 1) strcpy(line, " Controls");
    else if (i == MENU_ITEMS - 2) sprintf(line, " Traction ctrl %3s", tc_on ? "on" : "off");
    else {
      if (bests[i - 1] > 0) format_time(a, bests[i - 1]);
      sprintf(line, "%c%-8s%9s", i - 1 == track ? '>' : ' ', TRACKS[i - 1].name, a);
    }
    bool on = i == sel;
    color bg = on ? C_HUD_ACC : C_HUD_BG;
    eadk_display_push_rect_uniform((eadk_rect_t){MENU_X + 6, 46 + i * 30, MENU_W - 12, 26}, bg);
    eadk_display_draw_string(line, (eadk_point_t){MENU_X + 14, 50 + i * 30}, true, on ? C_HUD_BG : C_HUD_TX, bg);
  }
}

static void wait_release(void) {
  while (eadk_keyboard_scan()) eadk_timing_msleep(10);
}

// Runs the menu over the frozen game
static void menu(void) {
  int sel = 1 + track;
  bool controls = false;
  wait_release();
  draw_menu(sel, controls);
  eadk_keyboard_state_t prev = 0;
  while (true) {
    eadk_keyboard_state_t kb = eadk_keyboard_scan(), hit = kb & ~prev;
    prev = kb;
    eadk_timing_msleep(15);
    if (!hit) continue;
    if (controls) {
      controls = false;
    } else if (eadk_keyboard_key_down(hit, eadk_key_back)) {
      break;
    } else if (eadk_keyboard_key_down(hit, eadk_key_up) || eadk_keyboard_key_down(hit, eadk_key_left_parenthesis)) {
      sel = (sel + MENU_ITEMS - 1) % MENU_ITEMS;
    } else if (eadk_keyboard_key_down(hit, eadk_key_down) || eadk_keyboard_key_down(hit, eadk_key_multiplication)) {
      sel = (sel + 1) % MENU_ITEMS;
    } else if (eadk_keyboard_key_down(hit, eadk_key_ok) || eadk_keyboard_key_down(hit, eadk_key_exe)) {
      if (sel == MENU_ITEMS - 1) controls = true;
      else if (sel == MENU_ITEMS - 2) tc_on = !tc_on;
      else {
        if (sel > 0) select_track(sel - 1);
        break;
      }
    } else {
      continue;
    }
    draw_menu(sel, controls);
  }
  wait_release();  // so the key that closed it isn't also read by the game (Back would quit)
}

static void init(void) {
  C_SKY_TOP = rgb(88, 160, 226);
  C_FOG = rgb(206, 226, 238);
  C_GRASS = rgb(92, 158, 70);
  C_ROAD_A = rgb(84, 88, 96);
  C_ROAD_B = rgb(92, 96, 104);
  C_KICK_A = rgb(214, 118, 36);  // jump ramps: orange
  C_KICK_B = rgb(228, 136, 54);
  C_DECK_A = rgb(150, 112, 74);  // the tables: packed earth
  C_DECK_B = rgb(162, 124, 86);
  C_LAND_A = rgb(52, 120, 128);  // their landings: teal
  C_LAND_B = rgb(62, 134, 142);
  C_UNDER = rgb(56, 59, 64);  // a bridge's underside and sides
  C_WALL_A = rgb(236, 238, 240);
  C_WALL_B = rgb(196, 202, 210);
  C_LINE_W = rgb(226, 228, 230);
  C_SKID = rgb(44, 46, 50);
  C_TYRE = rgb(30, 31, 34);
  C_HUB = rgb(150, 156, 164);
  C_LINE_B = rgb(24, 24, 28);
  C_START = rgb(60, 130, 235);
  C_GATE = rgb(250, 210, 40);
  C_GATE_DONE = rgb(120, 112, 70);
  C_FINISH = rgb(225, 50, 45);
  C_LIGHT_STOP = rgb(255, 30, 25);
  C_LIGHT_GO = rgb(40, 130, 255);
  C_LIGHT_OFF = rgb(12, 12, 14);
  C_FLAP = rgb(200, 162, 72);  // the rear wing's flap, muted gold, so it shows against the carbon as it opens
  C_GHOST = rgb(150, 215, 255);
  C_AHEAD = rgb(70, 215, 100);
  C_GHOST_DARK = rgb(55, 85, 110);
  C_CAR = rgb(222, 44, 40);
  C_CABIN = rgb(34, 36, 40);  // carbon: wings, suspension, gearbox
  C_TRIM = rgb(236, 238, 240);
  C_HUD_BG = rgb(23, 24, 27);
  C_HUD_TX = rgb(237, 238, 240);
  C_HUD_ACC = rgb(255, 183, 52);
  build_track();
  reset_race();
  eadk_display_push_rect_uniform((eadk_rect_t){0, 0, UI_W, HUD_H}, C_HUD_BG);
  memset(hud_shown, 0, sizeof hud_shown);
}

#if !PLATFORM_DEVICE
// Simulator self-test: RACER_TEST=<dir> drives a lap on autopilot with a fixed time step,
// saves the rendered frames as PPM (the headless simulator can't read its screen back for apps) and prints the lap time, then exits.
static void write_ppm(const char* path, const color* px) {
  FILE* f = fopen(path, "wb");
  if (!f) return;
  fprintf(f, "P6\n%d %d\n255\n", W, H);
  for (int i = 0; i < W * H; i++) {
    unsigned char p[3] = {(unsigned char)((px[i] >> 11) << 3), (unsigned char)(((px[i] >> 5) & 63) << 2),
                          (unsigned char)((px[i] & 31) << 3)};
    fwrite(p, 1, 3, f);
  }
  fclose(f);
}

static int autopilot(void) {
  static float stuck;
  int t = car.near_idx + 7 < n_pts ? car.near_idx + 7 : n_pts - 1;
  float want = atan2f(px[t] - car.x, pz[t] - car.z), d = wrap_angle(want - car.heading);
  if (getenv("RACER_RECKLESS")) return K_UP | (d > 0.04f ? K_RIGHT : d < -0.04f ? K_LEFT : 0);  // flat out
  // Nose in a wall: back out, steering the other way
  stuck = fabsf(car.speed) < 1.5f ? stuck + 1.0f / 30 : 0;
  if (stuck > 1.0f) {
    if (stuck > 2.2f) stuck = 0;
    return K_DOWN | (d > 0 ? K_LEFT : K_RIGHT);
  }
  // Corner speed from the sharpest bend in the braking distance ahead: v = sqrt(grip * radius)
  float limit = 1e9f;
  int look = 4 + (int)(car.speed * car.speed / (2 * TUNE(T_BRAKE)) / 3);
  for (int k = 2; k < look && k < 40; k++) {
    int a = car.near_idx + k, b = a + 3, c = a + 6;
    if (c >= n_pts) break;
    float turn = fabsf(wrap_angle(atan2f(px[c] - px[b], pz[c] - pz[b]) - atan2f(px[b] - px[a], pz[b] - pz[a])));
    if (turn > 1e-3f) {  // with downforce the grip grows with the speed: settle v and the grip at v together
      float v = sqrtf(0.8f * TUNE(T_GRIP) * 9.0f / turn);
      for (int it = 0; it < 4; it++) v = sqrtf(0.8f * grip_at(fminf(v, TUNE(T_TOP))) * 9.0f / turn);
      limit = fminf(limit, v);
    }
  }
  static bool braking;  // hold the brake down to the corner speed, as a person would; flickering it reads as taps
  if (car.speed > limit + 2) braking = true;
  if (car.speed < limit - 2) braking = false;
  if (getenv("RACER_VCAP")) limit = fminf(limit, (float)atof(getenv("RACER_VCAP")));  // a slower driver, for the jumps
  int keys = braking ? K_DOWN : car.speed < limit ? K_UP : 0;
  if (car.air && !car.contact) {  // level the car to the road below the landing: throttle lifts the nose, the brake drops it
    int l = car.near_idx + 8 < n_pts ? car.near_idx + 8 : n_pts - 1;
    float want_p = atanf((ry[l] - ry[l - 1]) / fmaxf(sqrtf((px[l] - px[l - 1]) * (px[l] - px[l - 1]) + (pz[l] - pz[l - 1]) * (pz[l] - pz[l - 1])), 0.1f));
    keys = car.air_pitch < want_p - 0.04f ? K_UP : car.air_pitch > want_p + 0.04f ? K_DOWN : 0;
  }
  if (d > 0.04f) keys |= K_RIGHT;
  if (d < -0.04f) keys |= K_LEFT;
  return keys;
}

// Physics checks on open ground (no walls): RACER_PHYS=1 with RACER_TEST set.
static float peak_yaw_acc;  // the largest yaw acceleration seen: how jerky the rotation is
static void drive_open(int keys, float frame_dt, float seconds) {
  for (float t = 0; t < seconds; t += frame_dt) {
    car.phys_acc += frame_dt;
    while (car.phys_acc >= PHYS_DT) {
      float w = car.yaw_rate;
      physics(keys, PHYS_DT), car.phys_acc -= PHYS_DT;
      peak_yaw_acc = fmaxf(peak_yaw_acc, fabsf(car.yaw_rate - w) / PHYS_DT);
    }
  }
}
static void launch(float speed) {
  memset(&car, 0, sizeof car);
  car.vz = speed;  // heading 0 faces +z
  car.speed = speed;
}
static void phys_check(void) {
  launch(50);
  float t = 0;
  while (car.speed > 25 && t < 60) drive_open(0, PHYS_DT, PHYS_DT), t += PHYS_DT;
  printf("coast 50->25: %.1f s\n", t);
  {  // straight-line braking: it should stop straight, without the tyres sliding
    launch(80);
    float dist = 0, slip = 0;
    int slid = 0;
    t = 0;
    while (car.speed > 0.5f && t < 10) {
      float z0 = car.z;
      drive_open(K_DOWN, 1.0f / 30, 1.0f / 30), t += 1.0f / 30;
      dist += car.z - z0, slid += car.sliding, slip = fmaxf(slip, fabsf(car.heading));
    }
    printf("straight brake 80->0: %.2f s, %.0f units, sliding %d frames, heading drift %.3f rad\n", t, dist, slid, slip);
    launch(80);  // the same, coming out of a bend: a little yaw and sideways speed left over
    car.yaw_rate = 0.4f, car.vx = 4;
    slid = 0, slip = 0;
    for (int i = 0; i < 45; i++) {
      drive_open(K_DOWN, 1.0f / 30, 1.0f / 30), slid += car.sliding;
      slip = fmaxf(slip, fabsf(wrap_angle(atan2f(car.vx, car.vz) - car.heading)));
    }
    printf("  out of a bend: sliding %d/45 frames, max body slip %.3f rad, yaw at end %.2f\n", slid, slip, car.yaw_rate);
  }

  launch(30);
  launch(30);
  drive_open(K_RIGHT, 1.0f / 30, 1.5f);
  float lo = 1e9f, hi = -1e9f;
  for (int i = 0; i < 45; i++) {
    drive_open(K_RIGHT, 1.0f / 30, 1.0f / 30);
    lo = fminf(lo, car.yaw_rate), hi = fmaxf(hi, car.yaw_rate);
  }
  printf("full lock at 30 (coasting), 1.5-3 s: yaw %.2f..%.2f rad/s, speed %.1f, sliding %d\n", lo, hi, car.speed, car.sliding);

  launch(40);
  drive_open(K_UP | K_RIGHT, 1.0f / 30, 3);
  printf("full lock + throttle from 40, 3 s: yaw %.2f, speed %.1f, sliding %d\n", car.yaw_rate, car.speed, car.sliding);

  launch(45);
  drive_open(K_DOWN | K_RIGHT, 1.0f / 30, 0.5f);
  int slid = 0;
  float max_slip = 0;
  for (int i = 0; i < 75; i++) {
    drive_open(K_UP | K_RIGHT, 1.0f / 30, 1.0f / 30);
    slid += car.sliding;
    float vang = atan2f(car.vx, car.vz);
    max_slip = fmaxf(max_slip, fabsf(wrap_angle(vang - car.heading)));
  }
  drive_open(K_UP, 1.0f / 30, 1.0f);
  printf("  then steering released on throttle for 1 s: sliding %d, yaw %.2f\n", car.sliding, car.yaw_rate);
  printf("brake+turn 0.5 s then throttle+turn 2.5 s from 45: sliding %d/75 frames, max body slip %.2f rad, end speed %.1f\n", slid, max_slip, car.speed);

  launch(50);
  drive_open(K_UP | K_RIGHT, 1.0f / 30, 2);
  printf("full lock + throttle from 50, no brake, 2 s: sliding %d, lateral accel %.1f, speed %.1f\n", car.sliding,
         car.yaw_rate * car.speed, car.speed);
  launch(45);
  drive_open(K_UP | K_RIGHT, 1.0f / 30, 0.3f);
  drive_open(K_DOWN | K_RIGHT, 1.0f / 30, 0.15f);
  int held = 0;
  float most = 0;
  for (int i = 0; i < 60; i++) {
    drive_open(K_UP | K_RIGHT, 1.0f / 30, 1.0f / 30);
    held += car.sliding;
    most = fmaxf(most, fabsf(wrap_angle(atan2f(car.vx, car.vz) - car.heading)));
  }
  printf("brake tap 0.15 s then throttle+turn 2 s from 45: drifting %d/60 frames, max angle %.2f rad, speed %.1f\n", held, most, car.speed);
  {  // smoothness through a whole drift: entry, hold, exit. Peak yaw acceleration, and how often the angle's
     // rate of change flips direction (a wobble), counted after the entry
    launch(45);
    drive_open(K_UP | K_RIGHT, 1.0f / 30, 0.3f);
    peak_yaw_acc = 0;
    drive_open(K_DOWN | K_RIGHT, 1.0f / 30, 0.15f);
    float prev = 0, prev_d = 0;
    int flips = 0;
    for (int i = 0; i < 90; i++) {
      drive_open(i < 60 ? K_UP | K_RIGHT : K_UP, 1.0f / 30, 1.0f / 30);
      float a = wrap_angle(atan2f(car.vx, car.vz) - car.heading), d = a - prev;
      if (i > 10 && d * prev_d < 0 && fabsf(d) > 0.004f) flips++;
      prev = a, prev_d = d;
    }
    printf("drift smoothness (tap, 2 s held, 1 s release): peak yaw accel %.1f rad/s2, angle wobbles %d\n", peak_yaw_acc, flips);
  }
  drive_open(K_UP, 1.0f / 30, 0.8f);
  printf("  then steering released 0.8 s: drift %d, sliding %d\n", car.drift, car.sliding);

  launch(45);
  drive_open(K_UP | K_RIGHT, 1.0f / 30, 0.3f);
  drive_open(K_HAND | K_RIGHT, 1.0f / 30, 0.4f);
  held = 0, most = 0;
  for (int i = 0; i < 60; i++) {
    drive_open(K_UP | K_RIGHT, 1.0f / 30, 1.0f / 30);
    held += car.sliding;
    most = fmaxf(most, fabsf(wrap_angle(atan2f(car.vx, car.vz) - car.heading)));
  }
  printf("handbrake 0.4 s then throttle+turn 2 s from 45: drifting %d/60 frames, max angle %.2f rad, speed %.1f\n", held, most, car.speed);

  for (int k = 0; k < 3; k++) {
    float v0 = k == 0 ? 25 : k == 1 ? 40 : 60;
    launch(v0);
    drive_open(K_RIGHT, 1.0f / 30, 0.3f);
    drive_open(K_DOWN | K_RIGHT, 1.0f / 30, 0.15f);
    float sum = 0, spd = 0, turned = 0, dir = atan2f(car.vx, car.vz);
    for (int i = 0; i < 45; i++) {
      drive_open(K_UP | K_RIGHT, 1.0f / 30, 1.0f / 30);
      float nd = atan2f(car.vx, car.vz);
      if (i >= 15) sum += fabsf(wrap_angle(nd - car.heading)), spd += hypotf(car.vx, car.vz), turned += fabsf(wrap_angle(nd - dir));
      dir = nd;
    }
    // turn radius: distance covered over the angle the travel turned through
    printf("drift from %.0f: average angle %.2f rad at speed %.1f, turn radius %.1f (drift %d)\n", v0, sum / 30, spd / 30,
           spd / 30 * 1.0f / fmaxf(turned, 1e-3f), car.drift);
  }

  launch(40);
  float max_beta = 0, max_yaw = 0;
  for (int i = 0; i < 6; i++)
    for (int f = 0; f < 18; f++) {
      drive_open(K_UP | (i & 1 ? K_LEFT : K_RIGHT), 1.0f / 30, 1.0f / 30);
      float vl = car.vx * cosf(car.heading) - car.vz * sinf(car.heading);
      max_beta = fmaxf(max_beta, fabsf(atan2f(vl, fabsf(car.speed))));
      max_yaw = fmaxf(max_yaw, fabsf(car.yaw_rate));
    }
  printf("slalom, full lock left/right every 0.6 s at 40: max body slip %.2f rad, max yaw %.2f rad/s, speed %.1f\n", max_beta, max_yaw, car.speed);

  launch(0);
  drive_open(K_UP | K_RIGHT, 1.0f / 30, 3);
  printf("standing start, full lock: heading %.2f rad, speed %.1f, finite %d\n", car.heading, car.speed,
         isfinite(car.x) && isfinite(car.heading));

  float end[2][2];
  for (int k = 0; k < 2; k++) {
    float fdt = k ? 0.05f : 1.0f / 60;
    launch(0);
    drive_open(K_UP, fdt, 2);
    drive_open(K_UP | K_RIGHT, fdt, 1.5f);
    drive_open(K_DOWN | K_LEFT, fdt, 1);
    drive_open(0, fdt, 1);
    end[k][0] = car.x, end[k][1] = car.z;
  }
  printf("same inputs at 60 fps vs 20 fps: end points %.1f units apart\n",
         hypotf(end[0][0] - end[1][0], end[0][1] - end[1][1]));
}

// Suspension check (RACER_SUSP): the car level, braking, accelerating, on a kerb, over the sharpest crest and in
// the hardest corner of a lap, each rendered from behind (0) and the side (1), with its springs' state printed.
static void susp_shot(const char* dir, const char* name) {
  char path[512];
  for (int v = 0; v < 2; v++) {
    car.cam_yaw = wrap_angle(car.heading + v * 1.5708f), car.cam_y = car.y;
    render();
    snprintf(path, sizeof path, "%s/susp_%s%d.ppm", dir, name, v);
    write_ppm(path, test_frame);
  }
  printf("%-7s speed %5.1f load %.2f heave %+.3f pitch %+.3f roll %+.3f ride %.2f kroll %+.3f kpitch %+.3f\n", name,
         car.speed, car.load, car.heave, car.pitch, car.roll, car.ride, car.kroll, car.kpitch);
}
static void susp_place(int i, float across, float speed) {  // on point i, across from the centre line (+ left)
  reset_race();
  car.x = px[i] + nx[i] * across, car.z = pz[i] + nz[i] * across, car.y = car.cam_y = ry[i], car.near_idx = i;
  car.heading = car.cam_yaw = atan2f(px[i + 1] - px[i - 1], pz[i + 1] - pz[i - 1]);
  car.vx = sinf(car.heading) * speed, car.vz = cosf(car.heading) * speed, car.speed = speed, car.running = true;
}
static bool susp_check(const char* dir) {
  bool ok = true;
  susp_place(20, 0, 0);
  for (int f = 0; f < 30; f++) step(0, 1.0f / 30);
  susp_shot(dir, "level");
  susp_place(20, 0, 70);
  for (int f = 0; f < 9; f++) step(K_DOWN, 1.0f / 30);
  susp_shot(dir, "brake");
  susp_place(20, 0, 0);
  for (int f = 0; f < 12; f++) step(K_UP, 1.0f / 30);
  susp_shot(dir, "accel");
  int k = 10;
  while (k < n_pts - 10 && !(kerb_t[k] & 3)) k++;
  susp_place(k + 2, (kerb_t[k + 2] & 1 ? 1 : -1) * (hw[k + 2] - 1.4f), 30);
  for (int f = 0; f < 6; f++) step(0, 1.0f / 30);
  susp_shot(dir, "kerb");
  for (float in = 0.5f; in <= 3.6f; in += 0.5f) {  // the car's outer wheels this far in from the road's edge
    susp_place(k + 2, (kerb_t[k + 2] & 1 ? 1 : -1) * (hw[k + 2] - WX - in), 20);
    for (int f = 0; f < 6; f++) step(0, 1.0f / 30);
    printf("wheels %.1f in: kerb %.2f %.2f %.2f %.2f roll %+.3f ride %.2f\n", in, car.kerb[0], car.kerb[1], car.kerb[2],
           car.kerb[3], car.kroll, car.ride);
    if (in == 2.5f) susp_shot(dir, "half");
    bool left = kerb_t[k + 2] & 1;  // car space x is right: wheels 0 and 2 are the left ones
    const float* kl = car.kerb;  // the outer wheels, further up the ramp, rise more on both axles
    if (in == 0.5f) ok = left ? kl[0] > kl[1] && kl[2] > kl[3] : kl[1] > kl[0] && kl[3] > kl[2];
  }
  for (int n = 0; n < 6; n++) {
    char nm[8];
    sprintf(nm, "kseq%d", n);
    step(0, 1.0f / 60);
    susp_shot(dir, nm);
  }
  // the sharpest crest: the most negative change of slope
  int c = 20;
  for (int i = 20; i < n_pts - 20; i++)
    if (ry[i + 1] - 2 * ry[i] + ry[i - 1] < ry[c + 1] - 2 * ry[c] + ry[c - 1]) c = i;
  for (int pass = 0, at = -1; pass < 2; pass++) {  // find the lightest frame, then run it again to shoot it
    float lo = 9;
    susp_place(c - 15, 0, 75);
    for (int f = 0; f < 45; f++) {
      step(K_UP, 1.0f / 30);
      if (pass == 0 && car.load < lo) lo = car.load, at = f;
      if (pass == 1 && f == at) { susp_shot(dir, "crest"); break; }
    }
  }
  for (int pass = 0, at = -1; pass < 2; pass++) {  // and the hardest lean in a lap, off the kerbs
    float most = 0;
    reset_race();
    ghost_n = 0;  // the first pass's lap made a ghost that would sit on the car
    for (int f = 0; f < 30 * 60 && !car.finished; f++) {
      step(autopilot(), 1.0f / 30);
      if (pass == 0 && fabsf(car.roll) > most && !car.on_kerb) most = fabsf(car.roll), at = f;
      if (pass == 1 && f == at) { susp_shot(dir, "corner"); break; }
    }
  }
  return ok;
}

static int self_test(const char* dir) {
  for (int i = 0; i < T_COUNT; i++) {  // test overrides: RACER_T0=..., numbered as in the tuning table
    char k[16];
    sprintf(k, "RACER_T%d", i);
    if (getenv(k)) apex_tune[i].v = atof(getenv(k));
  }
  if (getenv("RACER_PHYS")) { phys_check(); return 0; }
  char path[512];
  test_frame = calloc(W * H, sizeof(color));
  if (getenv("RACER_ANGLES")) {  // the car from several angles, front wheels turned: checks the part ordering
    const float angles[] = {0, 0.5f, 1.05f, 1.57f, 2.45f};
    for (int k = 0; k < 5; k++) {
      car.delta = 0.35f;
      car.cam_yaw = wrap_angle(car.heading + angles[k]);
      render();
      sprintf(path, "%s/angle%d.ppm", dir, k);
      write_ppm(path, test_frame);
    }
    return 0;
  }
  if (getenv("RACER_SUSP")) {
    bool ok = susp_check(dir);
    printf("kerb lift: %s\n", ok ? "ok" : "FAILED (the inner wheels rise more than the outer ones)");
    return !ok;
  }
  if (getenv("RACER_BENCH")) {  // profiling: the lap again and again, rendered, with no ghost and no output
    for (int n = atoi(getenv("RACER_BENCH")); n > 0; n--) {
      reset_race();
      ghost_n = 0;
      for (int f = 0; !car.finished && f < 30 * 120; f++) step(autopilot(), 1.0f / 30), render();
    }
    return 0;
  }
  int shots[] = {1, 150, 300, 520};
  if (getenv("RACER_SHOTS")) sscanf(getenv("RACER_SHOTS"), "%d,%d,%d,%d", &shots[0], &shots[1], &shots[2], &shots[3]);
  int next = 0, frame = 0;
  while (!car.finished && frame < 30 * 120) {
    step(autopilot(), 1.0f / 30);
    frame++;
    render();  // every frame
    if (next < 4 && frame == shots[next]) {
      draw_hud();
      snprintf(path, sizeof path, "%s/render%d.ppm", dir, next);
      write_ppm(path, test_frame);
      next++;
    }
  }
  render();
  draw_hud();
  snprintf(path, sizeof path, "%s/render_end.ppm", dir);
  write_ppm(path, test_frame);
  printf("frames=%d finished=%d gates=%d time=%.2f wall_hits=%d top_speed=%.1f slide_frames=%d drift_frames=%d max_polys=%d/%d pts=%d\n",
         frame, car.finished, car.gates, car.last_time, wall_hits, top_speed, slide_frames, drift_frames,
         max_polys, MAX_POLYS, n_pts);
  printf("load %.2f..%.2f\n", load_lo, load_hi);
  { int z = 0; for (int i = 0; i < n_pts; i++) z += drs_zone[i]; printf("drs zone points=%d/%d drs_frames=%d\n", z, n_pts, drs_frames); }
  printf("air_frames=%d jumps=%d longest=%.1f\n", air_frames, n_jumps, longest_jump);
  reset_race();  // second run, 0.3 s behind the ghost of the first
  car.running = true;
  for (int f = 1, done = 0; f <= 1500 && done < 3; f++) {
    step(f <= 9 ? 0 : autopilot(), 1.0f / 30);
    if (car.finished) done++;
    int f0 = getenv("RACER_GSHOT") ? atoi(getenv("RACER_GSHOT")) : 60;  // the first frame's time, to catch it over a jump
    if (f == f0 || f == 300 || done == 2) {  // done == 2: just over the line, the gap showing
      render();
      draw_hud();
      snprintf(path, sizeof path, "%s/render_ghost%d.ppm", dir, f == f0 ? 0 : f == 300 ? 1 : 2);
      write_ppm(path, test_frame);
    }
  }
  printf("polygons refused for want of room: %d\n", dropped);
  {
    int nb = 0;
    for (int i = 0; i < n_pts; i++) nb += bridge[i];
    printf("bridge points: %d%s\n", nb, track == 2 && !nb ? " FAILED (Flow's corkscrew passes over the carousel)" : "");
  }
  printf("second run: %.2f, gap %+.2f\n", car.last_time, finish_delta);
  printf("ghost: %d samples, best %.2f\n", ghost_n, car.best_time);
  // The calculator's file records, on a fake copy: other files must come through every save untouched, and a
  // shorter record (a faster lap) must not move a file saved after it
  {
    static uint8_t fake[4096];
    static Sample body[MAX_GHOST];
    uint8_t* p = fake;
    SaveHead h1 = {SAVE_MAGIC, 1, 30, 50}, h2 = {SAVE_MAGIC, 2, 29, 20}, h3 = {SAVE_MAGIC, 3, 40, 80}, got;
    #define PUT_FILE(name, fill) do { uint16_t sz = (uint16_t)(2 + strlen(name) + 1 + 100); \
      memcpy(p, &sz, 2), strcpy((char*)p + 2, name), memset(p + 2 + strlen(name) + 1, fill, 100), p += sz; memset(p, 0, 2); } while (0)
    PUT_FILE("a.py", 'A');
    bool ok = store_put(fake, sizeof fake, &h1, sizeof h1, ghost, 50 * sizeof(Sample));
    uint8_t *end = fake, *mine;
    ok = ok && store_walk(fake, sizeof fake, &end, &mine);
    p = end;
    PUT_FILE("zz.py", 'Z');                                                 // a file saved after the record
    uint8_t* zz = end;
    uint8_t a_copy[107], zz_copy[108];  // the files, whole
    memcpy(a_copy, fake, sizeof a_copy), memcpy(zz_copy, zz, sizeof zz_copy);
    ok = ok && store_put(fake, sizeof fake, &h2, sizeof h2, ghost + 3, 20 * sizeof(Sample));  // shorter: in place
    size_t n = store_get(fake, sizeof fake, &got, sizeof got, body, sizeof body);
    ok = ok && n >= sizeof h2 + 20 * sizeof(Sample) && got.track == 2 && got.n == 20 && memcmp(body, ghost + 3, 20 * sizeof(Sample)) == 0;
    ok = ok && memcmp(zz, zz_copy, sizeof zz_copy) == 0 && memcmp(fake, a_copy, sizeof a_copy) == 0;
    ok = ok && store_walk(fake, sizeof fake, &end, &mine) && end == zz + sizeof zz_copy;  // nothing moved: zz.py still last
    ok = ok && store_put(fake, sizeof fake, &h3, sizeof h3, ghost + 5, 80 * sizeof(Sample));  // longer: moved to the end
    n = store_get(fake, sizeof fake, &got, sizeof got, body, sizeof body);
    ok = ok && n == sizeof h3 + 80 * sizeof(Sample) && got.track == 3 && memcmp(body, ghost + 5, 80 * sizeof(Sample)) == 0;
    ok = ok && memcmp(fake, a_copy, sizeof a_copy) == 0 && store_walk(fake, sizeof fake, &end, &mine) && mine;
    ok = ok && memcmp(mine - sizeof zz_copy, zz_copy, sizeof zz_copy) == 0 && rd16(mine + rd16(mine)) == 0;  // zz.py slid down whole
    ok = ok && !store_put(fake, 1500, &h3, sizeof h3, ghost, 200 * sizeof(Sample));  // too full: refused
    uint8_t bad[64] = {200, 0};                                          // a broken layout: refused
    ok = ok && !store_put(bad, sizeof bad, &h1, sizeof h1, ghost, 8);
    printf("file records: %s\n", ok ? "ok" : "FAILED");
  }
  return 0;
}
#endif

int main(int argc, char* argv[]) {
  init();
#if !PLATFORM_DEVICE
  const char* test = getenv("RACER_TEST");
  if (getenv("RACER_TRACK")) select_track(atoi(getenv("RACER_TRACK")) % N_TRACKS);
  if (test) return self_test(test);
#endif
  persist = true;
  for (int t = N_TRACKS - 1; t >= 0; t--) {  // each track's best for the menu, ending on the first track
    select_track(t);
    bests[t] = car.best_time;
  }
#if !PLATFORM_DEVICE
  if (getenv("RACER_TRACK")) select_track(atoi(getenv("RACER_TRACK")) % N_TRACKS);  // start on that track
#endif
#ifdef PROFILE
  {  // carry on the saved log: a restart (Home relaunches the app) mustn't write over the last run
    char keep_name[sizeof save_name];
    strcpy(keep_name, save_name), strcpy(save_name, "apexp.bin");
    uint32_t clock = 0;
    if (load_bytes(&prof_head, sizeof prof_head, prof_log, sizeof prof_log) != sizeof prof_head + sizeof prof_log || prof_head.magic != 0x46525041u)
      memset(prof_log, 0, sizeof prof_log), prof_head.magic = 0x46525041u, prof_head.next = 0, prof_head.clock = 0;
    clock = prof_head.clock;
    prof_log[prof_head.next++ % 64] = (ProfSample){255, 0, 0, {0}};  // a new run starts here
    prof_clock = clock;
    strcpy(save_name, keep_name);
  }
#endif
  uint64_t last = eadk_timing_millis(), fps_since = last;
  int frames = 0;
  while (true) {
    eadk_keyboard_state_t kb = eadk_keyboard_scan();
    if (eadk_keyboard_key_down(kb, eadk_key_back)) break;
    if (eadk_keyboard_key_down(kb, eadk_key_exe) || eadk_keyboard_key_down(kb, eadk_key_five)) reset_race();
    if (eadk_keyboard_key_down(kb, eadk_key_ok)) {
      menu();
      last = fps_since = eadk_timing_millis();
      frames = 0;
      continue;
    }
    // Inverted T on the keypad: ( accelerate, x brake/reverse, 6 left, / right; 4 handbrake
    int keys = (eadk_keyboard_key_down(kb, eadk_key_left_parenthesis) || eadk_keyboard_key_down(kb, eadk_key_up) ? K_UP : 0) |
               (eadk_keyboard_key_down(kb, eadk_key_multiplication) || eadk_keyboard_key_down(kb, eadk_key_down) ? K_DOWN : 0) |
               (eadk_keyboard_key_down(kb, eadk_key_six) || eadk_keyboard_key_down(kb, eadk_key_left) ? K_LEFT : 0) |
               (eadk_keyboard_key_down(kb, eadk_key_division) || eadk_keyboard_key_down(kb, eadk_key_right) ? K_RIGHT : 0) |
               (eadk_keyboard_key_down(kb, eadk_key_four) ? K_HAND : 0);
    uint64_t now = eadk_timing_millis();
    float dt = (now - last) / 1000.0f;
    last = now;
    if (++frames, now - fps_since >= 1000) {
#ifdef PROFILE
      for (int k = 0; k < PR_N; k++) prof_shown[k] = prof_ms[k] * 10 / frames, prof_ms[k] = 0;  // tenths of a ms a frame
      prof_polys = n_polys;
#if PLATFORM_DEVICE
      if (prof_mode == 4) {  // 10M passes of 10 dependent adds
        uint64_t t0 = eadk_timing_millis();
        uint32_t x = 0;
        for (uint32_t n = 10000000; n; n--)
          __asm__ volatile("adds %0,#1\n adds %0,#1\n adds %0,#1\n adds %0,#1\n adds %0,#1\n adds %0,#1\n adds %0,#1\n adds %0,#1\n adds %0,#1\n adds %0,#1" : "+l"(x));
        prof_clock = prof_head.clock = (uint32_t)(eadk_timing_millis() - t0);
      }
#endif
      if (prof_mode >= 5) {  // memory: 1.4 MB written to the strip (5) or the stack (7), 2.7 MB read from the polygons (6)
        uint64_t t0 = eadk_timing_millis();
        volatile uint32_t sum = 0, stack_buf[1024];
        if (prof_mode == 5) for (uint32_t r = 0; r < 100; r++) for (int i = 0; i < W * STRIP_H / 2; i++) ((volatile uint32_t*)strip)[i] = r;
        if (prof_mode == 6) for (uint32_t r = 0; r < 100; r++) for (unsigned i = 0; i < sizeof polys / 4; i++) sum += ((volatile uint32_t*)polys)[i];
        if (prof_mode == 7) for (uint32_t r = 0; r < 344; r++) for (int i = 0; i < 1024; i++) stack_buf[i] = r;
#if PLATFORM_DEVICE
        if (prof_mode == 9) {  // 2.7 MB read from this app's code in flash, as data (literal pools, const tables)
          const volatile uint32_t* code = (const volatile uint32_t*)((uintptr_t)&build_scene & ~(uintptr_t)3);
          for (uint32_t r = 0; r < 688; r++) for (int i = 0; i < 1024; i++) sum += code[i];
        }
#endif
        if (prof_mode == 8) for (uint32_t r = 0; r < 688; r++) for (int i = 0; i < 1024; i++) sum += stack_buf[i];  // 2.7 MB read from the stack
        prof_mem = (uint32_t)(eadk_timing_millis() - t0);
        prof_shown[PR_HUD] = prof_mem;  // logged in the HUD column
        uintptr_t sp = (uintptr_t)stack_buf;
        prof_shown[0] = sp >> 16, prof_shown[1] = sp & 0xFFFF;  // where the stack is, in the phys and scene columns
      }
      ProfSample* ps = &prof_log[prof_head.next++ % 64];
      ps->mode = (uint8_t)prof_mode, ps->fps = (uint8_t)(frames * 1000 / (int)(now - fps_since)), ps->polys = (uint16_t)n_polys;
      for (int k = 0; k < PR_N; k++) ps->v[k] = (uint16_t)prof_shown[k];
      char keep_name[sizeof save_name];
      strcpy(keep_name, save_name), strcpy(save_name, "apexp.bin");
      save_bytes(&prof_head, sizeof prof_head, prof_log, sizeof prof_log);
      strcpy(save_name, keep_name);
#endif
      fps = frames * 1000 / (int)(now - fps_since); frames = 0; fps_since = now;
    }
    if (dt > 0.05f) dt = 0.05f;
    PROF_START();
#ifdef PROFILE
    prof_mode = eadk_keyboard_key_down(kb, eadk_key_one) ? 1 : eadk_keyboard_key_down(kb, eadk_key_two) ? 2 : eadk_keyboard_key_down(kb, eadk_key_three) ? 3 : eadk_keyboard_key_down(kb, eadk_key_four) ? 4 : eadk_keyboard_key_down(kb, eadk_key_five) ? 5 : eadk_keyboard_key_down(kb, eadk_key_six) ? 6 : eadk_keyboard_key_down(kb, eadk_key_seven) ? 7 : eadk_keyboard_key_down(kb, eadk_key_eight) ? 8 : eadk_keyboard_key_down(kb, eadk_key_nine) ? 9 : 0;
#endif
    step(keys, dt);
    PROF(PR_PHYS);
    render();
    draw_hud();
    PROF(PR_HUD);
    if (car.finished) {  // hold the result for 2 s (Back still quits), then go again
      draw_result();
      uint64_t until = eadk_timing_millis() + 2000;
      bool quit = false;
      while (eadk_timing_millis() < until && !quit) quit = eadk_keyboard_key_down(eadk_keyboard_scan(), eadk_key_back);
      if (quit) break;
      reset_race();
      last = fps_since = eadk_timing_millis();
      frames = 0;
    }
  }
  return 0;
}
